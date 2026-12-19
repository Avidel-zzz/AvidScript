using System.Reflection.Metadata;
using AvidScript2.Compiler.Metadata;

namespace AvidScript2.Compiler.Wasm;

internal readonly record struct CfgTarget(int Id, bool IsExternal)
{
    public static readonly CfgTarget None = new(-1, true);
    public bool IsNone => Id < 0 && IsExternal;
}

internal enum CfgTerminatorKind
{
    Fallthrough,
    Jump,
    Leave,
    CondBranch,
    Switch,
    Return,
    Throw,
    Rethrow,
    Endfinally
}

internal sealed class CfgNode
{
    public int NodeId;
    public int OriginalBlockId;
    public List<CilInstruction> Instructions { get; } = new();
    public List<WasmValType> EntryStack { get; } = new();
    public CfgTerminatorKind TermKind;
    public CilInstruction? TerminatorInstruction;
    public CfgTarget FallthroughTarget = CfgTarget.None;
    public CfgTarget BranchTarget = CfgTarget.None;
    public CfgTarget[]? SwitchTargets;

    public CfgNode CloneWithNewId(int newNodeId)
    {
        var copy = new CfgNode
        {
            NodeId = newNodeId,
            OriginalBlockId = OriginalBlockId,
            TermKind = TermKind,
            TerminatorInstruction = TerminatorInstruction,
            FallthroughTarget = FallthroughTarget,
            BranchTarget = BranchTarget,
            SwitchTargets = SwitchTargets != null ? (CfgTarget[])SwitchTargets.Clone() : null
        };
        copy.Instructions.AddRange(Instructions);
        copy.EntryStack.AddRange(EntryStack);
        return copy;
    }

    public IEnumerable<CfgTarget> AllTargets()
    {
        switch (TermKind)
        {
            case CfgTerminatorKind.Fallthrough:
            case CfgTerminatorKind.Jump:
            case CfgTerminatorKind.Leave:
                if (!FallthroughTarget.IsNone) yield return FallthroughTarget;
                break;
            case CfgTerminatorKind.CondBranch:
                if (!FallthroughTarget.IsNone) yield return FallthroughTarget;
                if (!BranchTarget.IsNone) yield return BranchTarget;
                break;
            case CfgTerminatorKind.Switch:
                if (SwitchTargets != null)
                {
                    foreach (var t in SwitchTargets)
                        if (!t.IsNone) yield return t;
                }
                if (!FallthroughTarget.IsNone) yield return FallthroughTarget;
                break;
        }
    }

    public void RedirectIntraTarget(int oldNodeId, int newNodeId)
    {
        if (!FallthroughTarget.IsExternal && FallthroughTarget.Id == oldNodeId)
            FallthroughTarget = new CfgTarget(newNodeId, false);
        if (!BranchTarget.IsExternal && BranchTarget.Id == oldNodeId)
            BranchTarget = new CfgTarget(newNodeId, false);
        if (SwitchTargets != null)
        {
            for (int i = 0; i < SwitchTargets.Length; i++)
            {
                if (!SwitchTargets[i].IsExternal && SwitchTargets[i].Id == oldNodeId)
                    SwitchTargets[i] = new CfgTarget(newNodeId, false);
            }
        }
    }
}

internal readonly record struct StructuredScopeOpen(bool IsLoop, int TargetPos, int LoopEndPos);

internal sealed class StructuredCfgPlan
{
    public required List<CfgNode> OrderedNodes { get; init; }
    public required int[] NodeIdToPos { get; init; }
    public required List<StructuredScopeOpen>[] OpensAtPos { get; init; }
    public required int[] CloseCountBeforePos { get; init; }
    public required bool HasExternalExits { get; init; }
    public required bool NeedsRegionExitBlock { get; init; }
}

/// <summary>
/// General-purpose reducible CFG structuring engine (WebAssembly Stackifier + Loop Header Rotation +
/// 1-predecessor Basic Block Coalescing). Transforms arbitrary reducible CIL regions (loops, nested loops,
/// if/else, break, continue, switch, short-circuit logic) into direct WebAssembly block/loop/br_if
/// structured control flow without pc state-machine dispatch or br_table overhead.
/// Returns null on irreducible CFGs so the caller safely falls back to br_table dispatch.
/// </summary>
internal static class StructuredCfgBuilder
{
    internal sealed class BlockSummary
    {
        public required int Id { get; init; }
        public required List<CilInstruction> Instructions { get; init; }
        public required List<WasmValType>? EntryStack { get; init; }
    }

    public static StructuredCfgPlan? TryBuild(
        IReadOnlyList<BlockSummary> allBlocks,
        Dictionary<int, int> offsetToBlock,
        HashSet<int> regionBlockIds,
        int entryBlockId,
        bool isRootRegion,
        bool allowTransformations)
    {
        if (regionBlockIds.Count == 0 || !regionBlockIds.Contains(entryBlockId))
            return null;

        if (allBlocks[entryBlockId].EntryStack == null)
            return null;

        // Verify single-entry invariant for non-root sub-regions:
        // no block OUTSIDE regionBlockIds may branch to a block inside regionBlockIds other than entryBlockId.
        if (!isRootRegion)
        {
            foreach (var blk in allBlocks)
            {
                if (regionBlockIds.Contains(blk.Id) || blk.EntryStack == null) continue;
                foreach (int succId in GetRawSuccessors(blk, allBlocks.Count, offsetToBlock))
                {
                    if (succId != entryBlockId && regionBlockIds.Contains(succId))
                        return null;
                }
            }
        }

        // Build initial CfgNode graph for blocks in regionBlockIds
        var blockIdToNode = new Dictionary<int, int>(regionBlockIds.Count);
        var nodes = new List<CfgNode>(regionBlockIds.Count);
        foreach (int bId in regionBlockIds.OrderBy(x => x))
        {
            if (allBlocks[bId].EntryStack == null) continue;
            int nId = nodes.Count;
            blockIdToNode[bId] = nId;
            nodes.Add(new CfgNode { NodeId = nId, OriginalBlockId = bId });
        }

        if (!blockIdToNode.TryGetValue(entryBlockId, out int entryNodeId))
            return null;

        CfgTarget ResolveTarget(int targetBlockId)
        {
            if (targetBlockId < 0) return CfgTarget.None;
            if (blockIdToNode.TryGetValue(targetBlockId, out int nId))
                return new CfgTarget(nId, IsExternal: false);
            return new CfgTarget(targetBlockId, IsExternal: true);
        }

        foreach (var node in nodes)
        {
            var blk = allBlocks[node.OriginalBlockId];
            node.EntryStack.AddRange(blk.EntryStack!);
            if (blk.Instructions.Count == 0)
            {
                node.TermKind = CfgTerminatorKind.Fallthrough;
                node.FallthroughTarget = ResolveTarget(blk.Id + 1 < allBlocks.Count ? blk.Id + 1 : -1);
                continue;
            }

            var last = blk.Instructions[^1];
            int fallthroughBlk = blk.Id + 1 < allBlocks.Count ? blk.Id + 1 : -1;

            if (last.OpCode is ILOpCode.Br or ILOpCode.Br_s)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Jump;
                node.TerminatorInstruction = last;
                node.FallthroughTarget = ResolveTarget(offsetToBlock[last.IntArg]);
            }
            else if (last.OpCode is ILOpCode.Leave or ILOpCode.Leave_s)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Leave;
                node.TerminatorInstruction = last;
                node.FallthroughTarget = ResolveTarget(offsetToBlock[last.IntArg]);
            }
            else if (IsConditionalBranch(last.OpCode))
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.CondBranch;
                node.TerminatorInstruction = last;
                node.BranchTarget = ResolveTarget(offsetToBlock[last.IntArg]);
                node.FallthroughTarget = ResolveTarget(fallthroughBlk);
            }
            else if (last.OpCode == ILOpCode.Switch)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Switch;
                node.TerminatorInstruction = last;
                node.SwitchTargets = last.SwitchTargets!.Select(t => ResolveTarget(offsetToBlock[t])).ToArray();
                node.FallthroughTarget = ResolveTarget(fallthroughBlk);
            }
            else if (last.OpCode == ILOpCode.Ret)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Return;
                node.TerminatorInstruction = last;
            }
            else if (last.OpCode == ILOpCode.Throw)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Throw;
                node.TerminatorInstruction = last;
            }
            else if (last.OpCode == ILOpCode.Rethrow)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Rethrow;
                node.TerminatorInstruction = last;
            }
            else if (last.OpCode == ILOpCode.Endfinally)
            {
                for (int i = 0; i < blk.Instructions.Count - 1; i++) node.Instructions.Add(blk.Instructions[i]);
                node.TermKind = CfgTerminatorKind.Endfinally;
                node.TerminatorInstruction = last;
            }
            else
            {
                node.Instructions.AddRange(blk.Instructions);
                node.TermKind = CfgTerminatorKind.Fallthrough;
                node.FallthroughTarget = ResolveTarget(fallthroughBlk);
            }
        }

        // Compact to reachable nodes from entryNodeId
        (nodes, entryNodeId) = CompactReachable(nodes, entryNodeId);
        if (nodes.Count == 0) return null;

        // Analyze dominators, reducibility, and natural loops
        var analysis = AnalyzeCfg(nodes, entryNodeId);
        if (analysis == null) return null; // Irreducible CFG -> fallback to br_table

        if (allowTransformations)
        {
            // Optimization Pass A: Loop Header Rotation (converts top-tested for/while loops into
            // pre-header guarded bottom-tested do-while loops with a single br_if back-edge!)
            var rotatedHeaders = new HashSet<int>();
            for (int iter = 0; iter < 32; iter++)
            {
                int candidateHeader = -1;
                foreach (var kv in analysis.LoopBodies)
                {
                    int h = kv.Key;
                    var body = kv.Value;
                    if (rotatedHeaders.Contains(h) || body.Count < 2) continue;
                    var hNode = nodes[h];
                    if (hNode.EntryStack.Count != 0) continue;
                    if (hNode.TermKind != CfgTerminatorKind.CondBranch) continue;
                    if (hNode.Instructions.Count > 16) continue;
                    if (hNode.BranchTarget == hNode.FallthroughTarget) continue;

                    bool branchInLoop = !hNode.BranchTarget.IsExternal && body.Contains(hNode.BranchTarget.Id) && hNode.BranchTarget.Id != h;
                    bool fallInLoop = !hNode.FallthroughTarget.IsExternal && body.Contains(hNode.FallthroughTarget.Id) && hNode.FallthroughTarget.Id != h;
                    if (branchInLoop == fallInLoop) continue; // need exactly one inner target and one exit target

                    candidateHeader = h;
                    break;
                }

                if (candidateHeader < 0) break;

                var loopBody = analysis.LoopBodies[candidateHeader];
                int guardId = nodes.Count;
                var guardNode = nodes[candidateHeader].CloneWithNewId(guardId);
                nodes.Add(guardNode);
                rotatedHeaders.Add(candidateHeader);
                rotatedHeaders.Add(guardId);

                // Redirect all edges from OUTSIDE loopBody pointing to candidateHeader -> guardId
                for (int i = 0; i < nodes.Count - 1; i++)
                {
                    if (!loopBody.Contains(i))
                    {
                        nodes[i].RedirectIntraTarget(candidateHeader, guardId);
                    }
                }
                if (entryNodeId == candidateHeader)
                {
                    entryNodeId = guardId;
                }

                // Recompute reachability and dominators; remap rotatedHeaders through compaction
                var (compacted, newEntry, oldToNew) = CompactReachableWithMap(nodes, entryNodeId);
                nodes = compacted;
                entryNodeId = newEntry;
                var nextRotated = new HashSet<int>();
                foreach (int oldId in rotatedHeaders)
                {
                    if (oldId < oldToNew.Length && oldToNew[oldId] >= 0)
                        nextRotated.Add(oldToNew[oldId]);
                }
                rotatedHeaders = nextRotated;

                analysis = AnalyzeCfg(nodes, entryNodeId);
                if (analysis == null) return null;
            }

            // Optimization Pass B: 1-Predecessor Basic Block Coalescing
            // Merges A -> B when A unconditionally jumps/falls into B and B has sole predecessor A
            // (notably merges rotated loop body with its bottom condition latch so local.tee fires!).
            bool mergedAny = true;
            while (mergedAny)
            {
                mergedAny = false;
                var predCounts = new int[nodes.Count];
                for (int i = 0; i < nodes.Count; i++)
                {
                    foreach (var t in nodes[i].AllTargets())
                    {
                        if (!t.IsExternal) predCounts[t.Id]++;
                    }
                }

                for (int a = 0; a < nodes.Count; a++)
                {
                    var nodeA = nodes[a];
                    if (nodeA.TermKind is not (CfgTerminatorKind.Fallthrough or CfgTerminatorKind.Jump)) continue;
                    var tgt = nodeA.FallthroughTarget;
                    if (tgt.IsExternal || tgt.Id == a || tgt.Id == entryNodeId) continue;
                    int b = tgt.Id;
                    if (predCounts[b] != 1) continue;
                    var nodeB = nodes[b];
                    if (nodeB.EntryStack.Count != 0) continue;

                    // Merge B into A!
                    nodeA.Instructions.AddRange(nodeB.Instructions);
                    nodeA.TermKind = nodeB.TermKind;
                    nodeA.TerminatorInstruction = nodeB.TerminatorInstruction;
                    nodeA.FallthroughTarget = nodeB.FallthroughTarget;
                    nodeA.BranchTarget = nodeB.BranchTarget;
                    nodeA.SwitchTargets = nodeB.SwitchTargets;

                    (nodes, entryNodeId) = CompactReachable(nodes, entryNodeId);
                    mergedAny = true;
                    break;
                }
            }

            analysis = AnalyzeCfg(nodes, entryNodeId);
            if (analysis == null) return null;
        }

        // Step 3: Compute loop-contiguous topological block ordering
        var order = ComputeLoopContiguousOrder(nodes, entryNodeId, analysis);
        if (order == null) return null;

        int n = order.Count;
        var nodeIdToPos = new int[nodes.Count];
        Array.Fill(nodeIdToPos, -1);
        for (int p = 0; p < n; p++) nodeIdToPos[order[p].NodeId] = p;

        // Verify every natural loop is contiguous in order and record loop ranges [StartPos, EndPos]
        var loopEndAtStart = new int[n];
        Array.Fill(loopEndAtStart, -1);
        var loops = new List<(int StartPos, int EndPos)>();
        foreach (var kv in analysis.LoopBodies)
        {
            int startPos = nodeIdToPos[kv.Key];
            int endPos = startPos;
            foreach (int member in kv.Value)
            {
                int mp = nodeIdToPos[member];
                if (mp < startPos) return null;
                if (mp > endPos) endPos = mp;
            }
            if (endPos - startPos + 1 != kv.Value.Count) return null;
            loopEndAtStart[startPos] = endPos;
            loops.Add((startPos, endPos));
        }

        // Step 4: Determine all required forward block scopes and whether any external exits exist
        bool hasExternalExits = false;
        var minSrcForTarget = new Dictionary<int, int>();

        void RegisterForward(int srcPos, int dstPos)
        {
            if (dstPos <= srcPos) return;
            if (!minSrcForTarget.TryGetValue(dstPos, out int existing) || srcPos < existing)
                minSrcForTarget[dstPos] = srcPos;
        }

        for (int p = 0; p < n; p++)
        {
            var node = order[p];
            switch (node.TermKind)
            {
                case CfgTerminatorKind.Fallthrough:
                case CfgTerminatorKind.Jump:
                case CfgTerminatorKind.Leave:
                    if (node.FallthroughTarget.IsExternal)
                    {
                        if (!node.FallthroughTarget.IsNone || !isRootRegion || p < n - 1)
                            hasExternalExits = true;
                    }
                    else
                    {
                        int dstPos = nodeIdToPos[node.FallthroughTarget.Id];
                        if (dstPos > p && dstPos != p + 1)
                            RegisterForward(p, dstPos);
                    }
                    break;

                case CfgTerminatorKind.CondBranch:
                {
                    var t = node.BranchTarget;
                    var f = node.FallthroughTarget;
                    if (t == f)
                    {
                        if (t.IsExternal)
                        {
                            if (!t.IsNone || !isRootRegion || p < n - 1) hasExternalExits = true;
                        }
                        else
                        {
                            int dstPos = nodeIdToPos[t.Id];
                            if (dstPos > p && dstPos != p + 1) RegisterForward(p, dstPos);
                        }
                    }
                    else
                    {
                        if (t.IsExternal && (!t.IsNone || !isRootRegion || p < n - 1)) hasExternalExits = true;
                        if (f.IsExternal && (!f.IsNone || !isRootRegion || p < n - 1)) hasExternalExits = true;

                        bool fIsNext = !f.IsExternal && nodeIdToPos[f.Id] == p + 1;
                        bool tIsNext = !t.IsExternal && nodeIdToPos[t.Id] == p + 1;

                        if (fIsNext)
                        {
                            if (!t.IsExternal && nodeIdToPos[t.Id] > p)
                                RegisterForward(p, nodeIdToPos[t.Id]);
                        }
                        else if (tIsNext)
                        {
                            if (!f.IsExternal && nodeIdToPos[f.Id] > p)
                                RegisterForward(p, nodeIdToPos[f.Id]);
                        }
                        else
                        {
                            if (!t.IsExternal && nodeIdToPos[t.Id] > p)
                                RegisterForward(p, nodeIdToPos[t.Id]);
                            if (!f.IsExternal && nodeIdToPos[f.Id] > p)
                                RegisterForward(p, nodeIdToPos[f.Id]);
                        }
                    }
                    break;
                }

                case CfgTerminatorKind.Switch:
                {
                    bool allInternal = !node.FallthroughTarget.IsExternal
                        && node.SwitchTargets!.All(st => !st.IsExternal);
                    if (!allInternal) hasExternalExits = true;

                    foreach (var st in node.SwitchTargets!)
                    {
                        if (!st.IsExternal && nodeIdToPos[st.Id] > p)
                            RegisterForward(p, nodeIdToPos[st.Id]);
                    }
                    if (!node.FallthroughTarget.IsExternal)
                    {
                        int fPos = nodeIdToPos[node.FallthroughTarget.Id];
                        if (fPos > p && (allInternal || fPos != p + 1))
                            RegisterForward(p, fPos);
                    }
                    break;
                }

                case CfgTerminatorKind.Endfinally:
                    hasExternalExits = true;
                    break;
            }
        }

        // Step 5: Fixed-point scope nesting resolution (ensures 100% strict LIFO nesting of all blocks & loops)
        var targetList = minSrcForTarget.Keys.OrderBy(x => x).ToList();
        var openAt = new Dictionary<int, int>(minSrcForTarget);

        bool changed = true;
        int guardIterations = 0;
        while (changed && guardIterations++ < 1024)
        {
            changed = false;

            // Rule 1: If a forward block opens inside a loop [L.Start, L.End] and closes AFTER L.End,
            // it must open at L.Start (OUTSIDE loop L).
            foreach (int t in targetList)
            {
                int o = openAt[t];
                foreach (var (lStart, lEnd) in loops)
                {
                    if (lStart <= o && o <= lEnd && t > lEnd && o != lStart)
                    {
                        openAt[t] = lStart;
                        o = lStart;
                        changed = true;
                    }
                }
            }

            // Rule 2: Resolve any crossing pair of forward blocks [openAt[v], v) and [openAt[w], w) with v < w:
            // if openAt[v] < openAt[w] < v < w, pull openAt[w] back to openAt[v].
            for (int i = 0; i < targetList.Count; i++)
            {
                int v = targetList[i];
                int ov = openAt[v];
                for (int j = i + 1; j < targetList.Count; j++)
                {
                    int w = targetList[j];
                    int ow = openAt[w];
                    if (ov < ow && ow < v)
                    {
                        openAt[w] = ov;
                        changed = true;
                    }
                }
            }
        }
        if (changed) return null;

        // Step 6: Build OpensAtPos[0..n-1] and verify strict LIFO nesting via dry-run stack simulation
        var opensAtPos = new List<StructuredScopeOpen>[n];
        for (int p = 0; p < n; p++) opensAtPos[p] = new List<StructuredScopeOpen>();

        for (int p = 0; p < n; p++)
        {
            int lEnd = loopEndAtStart[p];
            var blocksHere = targetList.Where(t => openAt[t] == p).ToList();

            if (lEnd >= 0)
            {
                // Blocks closing AFTER loop end open OUTSIDE the loop (largest target outermost)
                foreach (int t in blocksHere.Where(t => t > lEnd).OrderByDescending(t => t))
                    opensAtPos[p].Add(new StructuredScopeOpen(IsLoop: false, TargetPos: t, LoopEndPos: -1));

                // Then open the loop itself
                opensAtPos[p].Add(new StructuredScopeOpen(IsLoop: true, TargetPos: p, LoopEndPos: lEnd));

                // Blocks closing AT OR BEFORE loop end open INSIDE the loop (largest target outermost)
                foreach (int t in blocksHere.Where(t => t <= lEnd).OrderByDescending(t => t))
                    opensAtPos[p].Add(new StructuredScopeOpen(IsLoop: false, TargetPos: t, LoopEndPos: -1));
            }
            else
            {
                foreach (int t in blocksHere.OrderByDescending(t => t))
                    opensAtPos[p].Add(new StructuredScopeOpen(IsLoop: false, TargetPos: t, LoopEndPos: -1));
            }
        }

        // Dry-run LIFO verification: verify every scope closes at exact top of stack!
        var closeCountBeforePos = new int[n + 1];
        var simStack = new List<StructuredScopeOpen>();
        for (int p = 0; p <= n; p++)
        {
            int closed = 0;
            while (simStack.Count > 0)
            {
                var top = simStack[^1];
                bool shouldClose = top.IsLoop ? (top.LoopEndPos == p - 1) : (top.TargetPos == p);
                if (!shouldClose) break;
                simStack.RemoveAt(simStack.Count - 1);
                closed++;
            }
            closeCountBeforePos[p] = closed;

            // Verify no deeper scope should have closed at p
            foreach (var rem in simStack)
            {
                if (rem.IsLoop && rem.LoopEndPos == p - 1) return null;
                if (!rem.IsLoop && rem.TargetPos == p) return null;
            }

            if (p < n)
            {
                foreach (var op in opensAtPos[p])
                    simStack.Add(op);
            }
        }

        if (simStack.Count != 0) return null;

        return new StructuredCfgPlan
        {
            OrderedNodes = order,
            NodeIdToPos = nodeIdToPos,
            OpensAtPos = opensAtPos,
            CloseCountBeforePos = closeCountBeforePos,
            HasExternalExits = hasExternalExits,
            NeedsRegionExitBlock = !isRootRegion || hasExternalExits
        };
    }

    private sealed class CfgAnalysis
    {
        public required List<int>[] IntraSuccs { get; init; }
        public required List<int>[] IntraPreds { get; init; }
        public required List<int>[] DagSuccs { get; init; }
        public required Dictionary<int, HashSet<int>> LoopBodies { get; init; }
    }

    private static CfgAnalysis? AnalyzeCfg(List<CfgNode> nodes, int entryId)
    {
        int n = nodes.Count;
        var succs = new List<int>[n];
        var preds = new List<int>[n];
        for (int i = 0; i < n; i++)
        {
            succs[i] = new List<int>(2);
            preds[i] = new List<int>(2);
        }

        for (int u = 0; u < n; u++)
        {
            foreach (var t in nodes[u].AllTargets())
            {
                if (t.IsExternal) continue;
                int v = t.Id;
                if (!succs[u].Contains(v)) succs[u].Add(v);
                if (!preds[v].Contains(u)) preds[v].Add(u);
            }
        }

        // Compute RPO for fast dominator convergence
        var visited = new bool[n];
        var postOrder = new List<int>(n);
        void Dfs(int u)
        {
            visited[u] = true;
            foreach (int v in succs[u])
                if (!visited[v]) Dfs(v);
            postOrder.Add(u);
        }
        Dfs(entryId);
        postOrder.Reverse(); // RPO
        if (postOrder.Count != n) return null;

        // Bitset dominators (words of 64 bits)
        int words = (n + 63) / 64;
        var dom = new ulong[n][];
        for (int i = 0; i < n; i++)
        {
            dom[i] = new ulong[words];
            if (i == entryId)
            {
                dom[i][i >> 6] |= 1UL << (i & 63);
            }
            else
            {
                for (int w = 0; w < words; w++) dom[i][w] = ulong.MaxValue;
            }
        }

        var tmp = new ulong[words];
        bool changed = true;
        while (changed)
        {
            changed = false;
            foreach (int u in postOrder)
            {
                if (u == entryId) continue;
                for (int w = 0; w < words; w++) tmp[w] = ulong.MaxValue;
                foreach (int p in preds[u])
                {
                    for (int w = 0; w < words; w++) tmp[w] &= dom[p][w];
                }
                tmp[u >> 6] |= 1UL << (u & 63);

                for (int w = 0; w < words; w++)
                {
                    if (dom[u][w] != tmp[w])
                    {
                        dom[u][w] = tmp[w];
                        changed = true;
                    }
                }
            }
        }

        bool Dominates(int a, int b) => (dom[b][a >> 6] & (1UL << (a & 63))) != 0;

        // Partition edges into dominator back-edges vs forward DAG edges
        var dagSuccs = new List<int>[n];
        var dagInDeg = new int[n];
        var loopBodies = new Dictionary<int, HashSet<int>>();

        for (int u = 0; u < n; u++) dagSuccs[u] = new List<int>(2);

        for (int u = 0; u < n; u++)
        {
            foreach (int v in succs[u])
            {
                if (Dominates(v, u))
                {
                    // Natural loop back-edge u -> v
                    if (!loopBodies.TryGetValue(v, out var body))
                    {
                        body = new HashSet<int> { v };
                        loopBodies[v] = body;
                    }
                    if (body.Add(u))
                    {
                        var work = new Stack<int>();
                        work.Push(u);
                        while (work.Count > 0)
                        {
                            int cur = work.Pop();
                            foreach (int p in preds[cur])
                            {
                                if (body.Add(p)) work.Push(p);
                            }
                        }
                    }
                }
                else
                {
                    dagSuccs[u].Add(v);
                    dagInDeg[v]++;
                }
            }
        }

        // Reducibility check: forward DAG MUST be acyclic (Kahn's algorithm visits all n nodes)
        var q = new Queue<int>();
        for (int i = 0; i < n; i++)
            if (dagInDeg[i] == 0) q.Enqueue(i);

        int visitedCount = 0;
        while (q.Count > 0)
        {
            int u = q.Dequeue();
            visitedCount++;
            foreach (int v in dagSuccs[u])
            {
                if (--dagInDeg[v] == 0) q.Enqueue(v);
            }
        }
        if (visitedCount != n) return null; // Irreducible!

        return new CfgAnalysis
        {
            IntraSuccs = succs,
            IntraPreds = preds,
            DagSuccs = dagSuccs,
            LoopBodies = loopBodies
        };
    }

    private static List<CfgNode>? ComputeLoopContiguousOrder(List<CfgNode> nodes, int entryId, CfgAnalysis analysis)
    {
        int n = nodes.Count;
        var inDeg = new int[n];
        for (int u = 0; u < n; u++)
            foreach (int v in analysis.DagSuccs[u])
                inDeg[v]++;

        var ready = new List<int>(n);
        for (int i = 0; i < n; i++)
            if (inDeg[i] == 0) ready.Add(i);

        var activeLoops = new Stack<int>();
        var remainingInLoop = new Dictionary<int, int>(analysis.LoopBodies.Count);
        foreach (var kv in analysis.LoopBodies) remainingInLoop[kv.Key] = kv.Value.Count;

        var order = new List<CfgNode>(n);
        int prevNode = -1;

        while (order.Count < n)
        {
            while (activeLoops.Count > 0 && remainingInLoop[activeLoops.Peek()] == 0)
                activeLoops.Pop();

            int requiredLoop = activeLoops.Count > 0 ? activeLoops.Peek() : -1;
            HashSet<int>? requiredBody = requiredLoop >= 0 ? analysis.LoopBodies[requiredLoop] : null;

            int bestIdx = -1;
            int bestScore = int.MaxValue;
            int prevFall = (prevNode >= 0 && !nodes[prevNode].FallthroughTarget.IsExternal)
                ? nodes[prevNode].FallthroughTarget.Id : -1;
            int prevBranch = (prevNode >= 0 && nodes[prevNode].TermKind == CfgTerminatorKind.CondBranch && !nodes[prevNode].BranchTarget.IsExternal)
                ? nodes[prevNode].BranchTarget.Id : -1;

            for (int i = 0; i < ready.Count; i++)
            {
                int cand = ready[i];
                if (requiredBody != null && !requiredBody.Contains(cand)) continue;

                // Score preference:
                // 0: immediate fallthrough of prevNode (zero-cost fallthrough!)
                // 1: immediate branch target of prevNode (allows inverted br_if fallthrough!)
                // 2: any other ready node, ordered by original block id to preserve source layout
                int tier = cand == prevFall ? 0 : (cand == prevBranch ? 1 : 2);
                int score = (tier << 20) + nodes[cand].OriginalBlockId;
                if (score < bestScore)
                {
                    bestScore = score;
                    bestIdx = i;
                }
            }

            if (bestIdx < 0) return null;

            int chosen = ready[bestIdx];
            ready.RemoveAt(bestIdx);
            order.Add(nodes[chosen]);
            prevNode = chosen;

            if (analysis.LoopBodies.ContainsKey(chosen))
            {
                activeLoops.Push(chosen);
            }
            foreach (int h in activeLoops)
            {
                if (analysis.LoopBodies[h].Contains(chosen))
                    remainingInLoop[h]--;
            }

            foreach (int v in analysis.DagSuccs[chosen])
            {
                if (--inDeg[v] == 0) ready.Add(v);
            }
        }

        return order;
    }

    private static (List<CfgNode> Nodes, int NewEntry) CompactReachable(List<CfgNode> nodes, int entryId)
    {
        var (c, e, _) = CompactReachableWithMap(nodes, entryId);
        return (c, e);
    }

    private static (List<CfgNode> Nodes, int NewEntry, int[] OldToNew) CompactReachableWithMap(List<CfgNode> nodes, int entryId)
    {
        var reachable = new bool[nodes.Count];
        var stack = new Stack<int>();
        reachable[entryId] = true;
        stack.Push(entryId);
        while (stack.Count > 0)
        {
            int u = stack.Pop();
            foreach (var t in nodes[u].AllTargets())
            {
                if (!t.IsExternal && !reachable[t.Id])
                {
                    reachable[t.Id] = true;
                    stack.Push(t.Id);
                }
            }
        }

        var oldToNew = new int[nodes.Count];
        Array.Fill(oldToNew, -1);
        var compacted = new List<CfgNode>(nodes.Count);
        for (int i = 0; i < nodes.Count; i++)
        {
            if (!reachable[i]) continue;
            oldToNew[i] = compacted.Count;
            nodes[i].NodeId = compacted.Count;
            compacted.Add(nodes[i]);
        }

        foreach (var node in compacted)
        {
            if (!node.FallthroughTarget.IsExternal)
                node.FallthroughTarget = new CfgTarget(oldToNew[node.FallthroughTarget.Id], false);
            if (!node.BranchTarget.IsExternal)
                node.BranchTarget = new CfgTarget(oldToNew[node.BranchTarget.Id], false);
            if (node.SwitchTargets != null)
            {
                for (int i = 0; i < node.SwitchTargets.Length; i++)
                {
                    if (!node.SwitchTargets[i].IsExternal)
                        node.SwitchTargets[i] = new CfgTarget(oldToNew[node.SwitchTargets[i].Id], false);
                }
            }
        }

        return (compacted, oldToNew[entryId], oldToNew);
    }

    private static IEnumerable<int> GetRawSuccessors(BlockSummary blk, int totalBlocks, Dictionary<int, int> offsetToBlock)
    {
        if (blk.Instructions.Count == 0)
        {
            if (blk.Id + 1 < totalBlocks) yield return blk.Id + 1;
            yield break;
        }
        var last = blk.Instructions[^1];
        switch (last.OpCode)
        {
            case ILOpCode.Br: case ILOpCode.Br_s:
            case ILOpCode.Leave: case ILOpCode.Leave_s:
                yield return offsetToBlock[last.IntArg];
                break;
            case ILOpCode.Switch:
                foreach (int t in last.SwitchTargets!) yield return offsetToBlock[t];
                if (blk.Id + 1 < totalBlocks) yield return blk.Id + 1;
                break;
            case ILOpCode.Ret: case ILOpCode.Throw: case ILOpCode.Rethrow: case ILOpCode.Endfinally:
                break;
            default:
                if (IsConditionalBranch(last.OpCode))
                    yield return offsetToBlock[last.IntArg];
                if (blk.Id + 1 < totalBlocks)
                    yield return blk.Id + 1;
                break;
        }
    }

    internal static bool IsConditionalBranch(ILOpCode op) => op is
        ILOpCode.Brfalse or ILOpCode.Brfalse_s or ILOpCode.Brtrue or ILOpCode.Brtrue_s or
        ILOpCode.Beq or ILOpCode.Beq_s or ILOpCode.Bge or ILOpCode.Bge_s or
        ILOpCode.Bgt or ILOpCode.Bgt_s or ILOpCode.Ble or ILOpCode.Ble_s or
        ILOpCode.Blt or ILOpCode.Blt_s or ILOpCode.Bne_un or ILOpCode.Bne_un_s or
        ILOpCode.Bge_un or ILOpCode.Bge_un_s or ILOpCode.Bgt_un or ILOpCode.Bgt_un_s or
        ILOpCode.Ble_un or ILOpCode.Ble_un_s or ILOpCode.Blt_un or ILOpCode.Blt_un_s;
}
