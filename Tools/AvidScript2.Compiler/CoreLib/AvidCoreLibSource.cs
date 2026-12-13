namespace AvidScript2.Compiler.CoreLib;

/// <summary>
/// Minimal zero-dependency C# CoreLib compiled directly alongside user scripts by Roslyn.
/// Enables full standard C# 12+ features (inheritance, interfaces, generics, List&lt;T&gt;,
/// strings, closures, nested try/catch/finally, and standard Roslyn async/await Task&lt;T&gt;
/// state machines + CancellationToken) with ZERO external CLR dependency.
/// </summary>
public static class AvidCoreLibSource
{
    public const string Source = """
namespace System
{
    public class Object
    {
        public Object() { }
        public virtual bool Equals(object obj) => this == obj;
        public virtual int GetHashCode() => 0;
        public virtual string ToString() => "Object";
    }

    public abstract class ValueType : Object
    {
        protected ValueType() { }
    }

    public abstract class Enum : ValueType
    {
        protected Enum() { }
    }

    public struct Void { }
    public struct Boolean { }
    public struct SByte { }
    public struct Byte { }
    public struct Int16 { }
    public struct UInt16 { }
    public struct Int32 { }
    public struct UInt32 { }
    public struct Int64 { }
    public struct UInt64 { }
    public struct Single { }
    public struct Double { }
    public struct Char { }
    public struct IntPtr { }
    public struct UIntPtr { }
    public struct RuntimeFieldHandle { }
    public struct RuntimeTypeHandle { }

    public sealed class String : Object
    {
        // Intrinsic: backed by WasmGC char array (array (mut i16)).
        public extern int Length { get; }
        public extern char this[int index] { get; }

        public static extern string Concat(string a, string b);
        public static string Concat(string a, string b, string c) => Concat(Concat(a, b), c);
        public static string Concat(object a, object b) => Concat(a == null ? "" : a.ToString(), b == null ? "" : b.ToString());
        public static extern bool Equals(string a, string b);
        public static bool operator ==(string a, string b) => Equals(a, b);
        public static bool operator !=(string a, string b) => !Equals(a, b);
        public override bool Equals(object obj) => obj is string s && Equals(this, s);
        public override string ToString() => this;
    }

    public abstract class Array : Object
    {
        public extern int Length { get; }
    }

    public abstract class Delegate : Object { }
    public abstract class MulticastDelegate : Delegate { }

    public delegate void Action();
    public delegate void Action<in T>(T arg);
    public delegate TResult Func<out TResult>();
    public delegate TResult Func<in T, out TResult>(T arg);
    public delegate TResult Func<in T1, in T2, out TResult>(T1 arg1, T2 arg2);

    public interface IDisposable
    {
        void Dispose();
    }

    public abstract class Attribute : Object { }

    [AttributeUsage(AttributeTargets.All)]
    public sealed class AttributeUsageAttribute : Attribute
    {
        public AttributeUsageAttribute(AttributeTargets validOn) { }
        public bool AllowMultiple { get; set; }
        public bool Inherited { get; set; }
    }

    public enum AttributeTargets
    {
        All = 0x7FFF,
        Class = 4,
        Struct = 8,
        Method = 64,
        Property = 128,
        Field = 256,
        Parameter = 2048
    }

    public sealed class ParamArrayAttribute : Attribute { }

    public class Exception : Object
    {
        private string _message;
        public Exception() { _message = ""; }
        public Exception(string message) { _message = message; }
        public string Message => _message;
    }

    public class SystemException : Exception
    {
        public SystemException() : base() { }
        public SystemException(string message) : base(message) { }
    }

    public class InvalidOperationException : SystemException
    {
        public InvalidOperationException() : base() { }
        public InvalidOperationException(string message) : base(message) { }
    }

    public class ArgumentException : SystemException
    {
        public ArgumentException() : base() { }
        public ArgumentException(string message) : base(message) { }
    }

    public class ArgumentNullException : ArgumentException
    {
        public ArgumentNullException() : base() { }
        public ArgumentNullException(string message) : base(message) { }
    }

    public class NullReferenceException : SystemException
    {
        public NullReferenceException() : base() { }
    }

    public class IndexOutOfRangeException : SystemException
    {
        public IndexOutOfRangeException() : base() { }
    }

    public class OperationCanceledException : SystemException
    {
        private System.Threading.CancellationToken _token;
        public OperationCanceledException() : base() { }
        public OperationCanceledException(System.Threading.CancellationToken token) : base()
        {
            _token = token;
        }
        public System.Threading.CancellationToken CancellationToken => _token;
    }
}

namespace System.Collections.Generic
{
    public interface IEnumerator<out T> : IDisposable
    {
        T Current { get; }
        bool MoveNext();
    }

    public interface IEnumerable<out T>
    {
        IEnumerator<T> GetEnumerator();
    }

    public class List<T> : IEnumerable<T>
    {
        private T[] _items;
        private int _count;

        public List()
        {
            _items = new T[4];
            _count = 0;
        }

        public List(int capacity)
        {
            _items = new T[capacity > 0 ? capacity : 4];
            _count = 0;
        }

        public int Count => _count;

        public T this[int index]
        {
            get
            {
                if (index < 0 || index >= _count) throw new IndexOutOfRangeException();
                return _items[index];
            }
            set
            {
                if (index < 0 || index >= _count) throw new IndexOutOfRangeException();
                _items[index] = value;
            }
        }

        public void Add(T item)
        {
            if (_count == _items.Length)
            {
                int newCap = _items.Length == 0 ? 4 : _items.Length * 2;
                T[] next = new T[newCap];
                for (int i = 0; i < _count; i++)
                {
                    next[i] = _items[i];
                }
                _items = next;
            }
            _items[_count] = item;
            _count = _count + 1;
        }

        public void Clear()
        {
            _count = 0;
        }

        public Enumerator GetEnumerator() => new Enumerator(this);

        IEnumerator<T> IEnumerable<T>.GetEnumerator() => new Enumerator(this);

        public sealed class Enumerator : IEnumerator<T>
        {
            private readonly List<T> _list;
            private int _index;

            public Enumerator(List<T> list)
            {
                _list = list;
                _index = -1;
            }

            public T Current => _list[_index];

            public bool MoveNext()
            {
                int next = _index + 1;
                if (next < _list._count)
                {
                    _index = next;
                    return true;
                }
                return false;
            }

            public void Dispose() { }
        }
    }
}

namespace System.Threading
{
    public sealed class CancellationTokenSource : IDisposable
    {
        private static int _nextId = 1;
        internal int _id;
        internal bool _isCanceled;
        private System.Collections.Generic.List<Action> _callbacks;

        public CancellationTokenSource()
        {
            _id = _nextId;
            _nextId = _nextId + 1;
            _isCanceled = false;
            _callbacks = null;
        }

        public bool IsCancellationRequested => _isCanceled;

        public CancellationToken Token => new CancellationToken(this);

        public void Cancel()
        {
            if (_isCanceled) return;
            _isCanceled = true;
            if (_callbacks != null)
            {
                int n = _callbacks.Count;
                for (int i = 0; i < n; i++)
                {
                    _callbacks[i]();
                }
                _callbacks.Clear();
            }
        }

        internal void Register(Action callback)
        {
            if (_isCanceled)
            {
                callback();
                return;
            }
            if (_callbacks == null)
            {
                _callbacks = new System.Collections.Generic.List<Action>();
            }
            _callbacks.Add(callback);
        }

        public void Dispose() { }
    }

    public struct CancellationToken
    {
        private readonly CancellationTokenSource _source;

        internal CancellationToken(CancellationTokenSource source)
        {
            _source = source;
        }

        public static CancellationToken None => new CancellationToken(null);

        public bool IsCancellationRequested => _source != null && _source._isCanceled;

        public int Identity => _source == null ? 0 : _source._id;

        public void ThrowIfCancellationRequested()
        {
            if (IsCancellationRequested)
            {
                throw new OperationCanceledException(this);
            }
        }

        internal void Register(Action callback)
        {
            if (_source != null)
            {
                _source.Register(callback);
            }
        }
    }
}

namespace System.Runtime.CompilerServices
{
    public static class RuntimeHelpers
    {
        public static void InitializeArray(Array array, RuntimeFieldHandle fldHandle) { }
    }

    public interface INotifyCompletion
    {
        void OnCompleted(Action continuation);
    }

    public interface ICriticalNotifyCompletion : INotifyCompletion
    {
        void UnsafeOnCompleted(Action continuation);
    }

    public interface IAsyncStateMachine
    {
        void MoveNext();
        void SetStateMachine(IAsyncStateMachine stateMachine);
    }

    public sealed class AsyncStateMachineAttribute : Attribute
    {
        public AsyncStateMachineAttribute(object stateMachineType) { }
    }

    public sealed class CompilerGeneratedAttribute : Attribute { }
    public sealed class ExtensionAttribute : Attribute { }

    public struct TaskAwaiter : ICriticalNotifyCompletion
    {
        private readonly System.Threading.Tasks.Task _task;
        internal TaskAwaiter(System.Threading.Tasks.Task task) { _task = task; }
        public bool IsCompleted => _task.IsCompleted;
        public void OnCompleted(Action continuation) => _task.AddContinuation(continuation);
        public void UnsafeOnCompleted(Action continuation) => _task.AddContinuation(continuation);
        public void GetResult() => _task.ThrowIfFaulted();
    }

    public struct TaskAwaiter<TResult> : ICriticalNotifyCompletion
    {
        private readonly System.Threading.Tasks.Task<TResult> _task;
        internal TaskAwaiter(System.Threading.Tasks.Task<TResult> task) { _task = task; }
        public bool IsCompleted => _task.IsCompleted;
        public void OnCompleted(Action continuation) => _task.AddContinuation(continuation);
        public void UnsafeOnCompleted(Action continuation) => _task.AddContinuation(continuation);
        public TResult GetResult() => _task.GetResultInternal();
    }

    public struct AsyncTaskMethodBuilder
    {
        private System.Threading.Tasks.Task _task;

        public static AsyncTaskMethodBuilder Create()
        {
            AsyncTaskMethodBuilder b = default;
            b._task = new System.Threading.Tasks.Task();
            return b;
        }

        public System.Threading.Tasks.Task Task => _task;

        public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
        {
            stateMachine.MoveNext();
        }

        public void SetStateMachine(IAsyncStateMachine stateMachine) { }

        public void SetResult()
        {
            _task.Complete();
        }

        public void SetException(Exception exception)
        {
            _task.Fault(exception);
        }

        public void AwaitOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
            where TAwaiter : INotifyCompletion
            where TStateMachine : IAsyncStateMachine
        {
            if (_task._stateMachine == null) _task._stateMachine = stateMachine;
            System.Threading.Tasks.Task t = _task;
            awaiter.OnCompleted(() => t._stateMachine.MoveNext());
        }

        public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
            where TAwaiter : ICriticalNotifyCompletion
            where TStateMachine : IAsyncStateMachine
        {
            if (_task._stateMachine == null) _task._stateMachine = stateMachine;
            System.Threading.Tasks.Task t = _task;
            awaiter.UnsafeOnCompleted(() => t._stateMachine.MoveNext());
        }
    }

    public struct AsyncTaskMethodBuilder<TResult>
    {
        private System.Threading.Tasks.Task<TResult> _task;

        public static AsyncTaskMethodBuilder<TResult> Create()
        {
            AsyncTaskMethodBuilder<TResult> b = default;
            b._task = new System.Threading.Tasks.Task<TResult>();
            return b;
        }

        public System.Threading.Tasks.Task<TResult> Task => _task;

        public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
        {
            stateMachine.MoveNext();
        }

        public void SetStateMachine(IAsyncStateMachine stateMachine) { }

        public void SetResult(TResult result)
        {
            _task.CompleteResult(result);
        }

        public void SetException(Exception exception)
        {
            _task.Fault(exception);
        }

        public void AwaitOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
            where TAwaiter : INotifyCompletion
            where TStateMachine : IAsyncStateMachine
        {
            if (_task._stateMachine == null) _task._stateMachine = stateMachine;
            System.Threading.Tasks.Task<TResult> t = _task;
            awaiter.OnCompleted(() => t._stateMachine.MoveNext());
        }

        public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
            where TAwaiter : ICriticalNotifyCompletion
            where TStateMachine : IAsyncStateMachine
        {
            if (_task._stateMachine == null) _task._stateMachine = stateMachine;
            System.Threading.Tasks.Task<TResult> t = _task;
            awaiter.UnsafeOnCompleted(() => t._stateMachine.MoveNext());
        }
    }

    public sealed class AsyncVoidBox
    {
        public IAsyncStateMachine StateMachine;
    }

    public struct AsyncVoidMethodBuilder
    {
        private AsyncVoidBox _box;
        public static Exception LastUnhandledException;

        public static AsyncVoidMethodBuilder Create()
        {
            AsyncVoidMethodBuilder b = default;
            b._box = new AsyncVoidBox();
            return b;
        }

        public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
        {
            stateMachine.MoveNext();
        }

        public void SetStateMachine(IAsyncStateMachine stateMachine) { }
        public void SetResult() { }
        public void SetException(Exception exception)
        {
            LastUnhandledException = exception;
        }

        public void AwaitOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
            where TAwaiter : INotifyCompletion
            where TStateMachine : IAsyncStateMachine
        {
            if (_box.StateMachine == null) _box.StateMachine = stateMachine;
            AsyncVoidBox box = _box;
            awaiter.OnCompleted(() => box.StateMachine.MoveNext());
        }

        public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
            where TAwaiter : ICriticalNotifyCompletion
            where TStateMachine : IAsyncStateMachine
        {
            if (_box.StateMachine == null) _box.StateMachine = stateMachine;
            AsyncVoidBox box = _box;
            awaiter.UnsafeOnCompleted(() => box.StateMachine.MoveNext());
        }
    }
}

namespace System.Threading.Tasks
{
    public class Task
    {
        protected bool _completed;
        protected Exception _exception;
        private System.Collections.Generic.List<Action> _continuations;
        internal System.Runtime.CompilerServices.IAsyncStateMachine _stateMachine;

        public Task()
        {
            _completed = false;
            _exception = null;
            _continuations = null;
        }

        public bool IsCompleted => _completed;
        public bool IsFaulted => _completed && _exception != null;
        public Exception Exception => _exception;

        internal void AddContinuation(Action continuation)
        {
            if (_completed)
            {
                continuation();
                return;
            }
            if (_continuations == null)
            {
                _continuations = new System.Collections.Generic.List<Action>();
            }
            _continuations.Add(continuation);
        }

        internal void Complete()
        {
            if (_completed) return;
            _completed = true;
            RunContinuations();
        }

        internal void Fault(Exception ex)
        {
            if (_completed) return;
            _exception = ex;
            _completed = true;
            RunContinuations();
        }

        protected void RunContinuations()
        {
            if (_continuations == null) return;
            int n = _continuations.Count;
            for (int i = 0; i < n; i++)
            {
                _continuations[i]();
            }
            _continuations.Clear();
        }

        internal void ThrowIfFaulted()
        {
            if (_exception != null)
            {
                throw _exception;
            }
        }

        public System.Runtime.CompilerServices.TaskAwaiter GetAwaiter()
        {
            return new System.Runtime.CompilerServices.TaskAwaiter(this);
        }

        public static Task DelayTicks(int ticks, System.Threading.CancellationToken token = default)
        {
            return AvidScript.AvidScheduler.DelayTicks(ticks, token);
        }
    }

    public class Task<TResult> : Task
    {
        private TResult _result;

        public Task() : base() { }

        public TResult Result => GetResultInternal();

        internal void CompleteResult(TResult result)
        {
            if (_completed) return;
            _result = result;
            _completed = true;
            RunContinuations();
        }

        internal TResult GetResultInternal()
        {
            ThrowIfFaulted();
            return _result;
        }

        public new System.Runtime.CompilerServices.TaskAwaiter<TResult> GetAwaiter()
        {
            return new System.Runtime.CompilerServices.TaskAwaiter<TResult>(this);
        }

        public static Task<TResult> FromResult(TResult value)
        {
            Task<TResult> t = new Task<TResult>();
            t.CompleteResult(value);
            return t;
        }
    }
}

namespace AvidScript
{
    public sealed class AvidExportAttribute : System.Attribute
    {
        public string Name { get; }
        public AvidExportAttribute(string name) { Name = name; }
    }

    public sealed class AvidImportAttribute : System.Attribute
    {
        public string Module { get; }
        public string Name { get; }
        public AvidImportAttribute(string module, string name) { Module = module; Name = name; }
    }

    public sealed class UClassAttribute : System.Attribute
    {
        public bool Blueprintable { get; set; }
        public bool BlueprintType { get; set; }
    }

    public sealed class UPropertyAttribute : System.Attribute
    {
        public bool EditAnywhere { get; set; }
        public bool BlueprintReadWrite { get; set; }
        public bool BlueprintReadOnly { get; set; }
        public string Category { get; set; }
        public string ReplicatedUsing { get; set; }
    }

    public sealed class UFunctionAttribute : System.Attribute
    {
        public bool BlueprintCallable { get; set; }
        public bool BlueprintPure { get; set; }
        public bool BlueprintNativeEvent { get; set; }
        public bool Server { get; set; }
        public bool Client { get; set; }
        public bool NetMulticast { get; set; }
        public bool Reliable { get; set; }
        public string Category { get; set; }
    }

    public struct FVector
    {
        public double X;
        public double Y;
        public double Z;

        public FVector(double x, double y, double z)
        {
            X = x;
            Y = y;
            Z = z;
        }

        public static FVector Zero => new FVector(0.0, 0.0, 0.0);
        public static FVector operator +(FVector a, FVector b) => new FVector(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
        public static FVector operator -(FVector a, FVector b) => new FVector(a.X - b.X, a.Y - b.Y, a.Z - b.Z);
        public static FVector operator *(FVector v, double s) => new FVector(v.X * s, v.Y * s, v.Z * s);
    }

    public struct FRotator
    {
        public double Pitch;
        public double Yaw;
        public double Roll;

        public FRotator(double pitch, double yaw, double roll)
        {
            Pitch = pitch;
            Yaw = yaw;
            Roll = roll;
        }

        public static FRotator Zero => new FRotator(0.0, 0.0, 0.0);
    }

    /// <summary>
    /// Direct 1-opcode linear memory scratch buffer intrinsics for zero-allocation LWC vector/string FFI.
    /// Layout: [0..4095] transient host calls, [4096..16383] inbound UFunction params, [16384..32767] outbound returns.
    /// </summary>
    public static class UeScratch
    {
        public const int HostOffset = 0;
        public const int InboundParamsOffset = 4096;
        public const int OutboundReturnOffset = 16384;

        public static extern int ReadI32(int byteOffset);
        public static extern void WriteI32(int byteOffset, int value);
        public static extern long ReadI64(int byteOffset);
        public static extern void WriteI64(int byteOffset, long value);
        public static extern float ReadF32(int byteOffset);
        public static extern void WriteF32(int byteOffset, float value);
        public static extern double ReadF64(int byteOffset);
        public static extern void WriteF64(int byteOffset, double value);
        public static extern ushort ReadU16(int byteOffset);
        public static extern void WriteU16(int byteOffset, ushort value);
        public static extern string ReadStringUtf16(int byteOffset, int charCount);

        public static int WriteStringUtf16(int byteOffset, string text)
        {
            if (text == null) return 0;
            int len = text.Length;
            for (int i = 0; i < len; i++)
            {
                WriteU16(byteOffset + (i << 1), (ushort)text[i]);
            }
            return len;
        }

        public static FVector ReadVector(int byteOffset)
        {
            return new FVector(ReadF64(byteOffset), ReadF64(byteOffset + 8), ReadF64(byteOffset + 16));
        }

        public static void WriteVector(int byteOffset, FVector v)
        {
            WriteF64(byteOffset, v.X);
            WriteF64(byteOffset + 8, v.Y);
            WriteF64(byteOffset + 16, v.Z);
        }

        public static FRotator ReadRotator(int byteOffset)
        {
            return new FRotator(ReadF64(byteOffset), ReadF64(byteOffset + 8), ReadF64(byteOffset + 16));
        }

        public static void WriteRotator(int byteOffset, FRotator r)
        {
            WriteF64(byteOffset, r.Pitch);
            WriteF64(byteOffset + 8, r.Yaw);
            WriteF64(byteOffset + 16, r.Roll);
        }
    }

    /// <summary>
    /// Data-Oriented Batch Transform Channel: reads/writes up to 4,096 Actors' 64-bit LWC FVectors
    /// in a single FFI crossing while enforcing {Slot, Generation} safety on every single handle.
    /// Memory layout in linear scratch: [65536..98303] handles (i64[N]), [98304..196607] vectors (f64[N*3]).
    /// </summary>
    public static class UeBatch
    {
        public const int HandlesOffset = 65536;
        public const int VectorsOffset = 98304;
        public const int MaxBatchCount = 4096;

        public static void SetHandle(int index, long handle)
        {
            UeScratch.WriteI64(HandlesOffset + (index << 3), handle);
        }

        public static int ReadActorLocations(int count)
        {
            return UeHost.BatchReadLocations(HandlesOffset, VectorsOffset, count);
        }

        public static int WriteActorLocations(int count)
        {
            return UeHost.BatchWriteLocations(HandlesOffset, VectorsOffset, count);
        }

        public static double GetX(int index) => UeScratch.ReadF64(VectorsOffset + index * 24);
        public static double GetY(int index) => UeScratch.ReadF64(VectorsOffset + index * 24 + 8);
        public static double GetZ(int index) => UeScratch.ReadF64(VectorsOffset + index * 24 + 16);

        public static void SetXYZ(int index, double x, double y, double z)
        {
            int off = VectorsOffset + index * 24;
            UeScratch.WriteF64(off, x);
            UeScratch.WriteF64(off + 8, y);
            UeScratch.WriteF64(off + 16, z);
        }
    }

    public static class UeHost
    {
        [AvidImport("ue", "prop_get_i32")] public static extern int PropGetI32(long handle, int propIndex);
        [AvidImport("ue", "prop_set_i32")] public static extern void PropSetI32(long handle, int propIndex, int value);
        [AvidImport("ue", "prop_get_i64")] public static extern long PropGetI64(long handle, int propIndex);
        [AvidImport("ue", "prop_set_i64")] public static extern void PropSetI64(long handle, int propIndex, long value);
        [AvidImport("ue", "prop_get_f32")] public static extern float PropGetF32(long handle, int propIndex);
        [AvidImport("ue", "prop_set_f32")] public static extern void PropSetF32(long handle, int propIndex, float value);
        [AvidImport("ue", "prop_get_f64")] public static extern double PropGetF64(long handle, int propIndex);
        [AvidImport("ue", "prop_set_f64")] public static extern void PropSetF64(long handle, int propIndex, double value);
        [AvidImport("ue", "prop_get_bool")] public static extern int PropGetBool(long handle, int propIndex);
        [AvidImport("ue", "prop_set_bool")] public static extern void PropSetBool(long handle, int propIndex, int value);
        [AvidImport("ue", "prop_get_str")] public static extern int PropGetStr(long handle, int propIndex, int outOffset, int maxChars);
        [AvidImport("ue", "prop_set_str")] public static extern void PropSetStr(long handle, int propIndex, int inOffset, int charCount);
        [AvidImport("ue", "prop_get_vec3")] public static extern int PropGetVec3(long handle, int propIndex, int outOffset);
        [AvidImport("ue", "prop_set_vec3")] public static extern void PropSetVec3(long handle, int propIndex, int inOffset);
        [AvidImport("ue", "prop_get_rot3")] public static extern int PropGetRot3(long handle, int propIndex, int outOffset);
        [AvidImport("ue", "prop_set_rot3")] public static extern void PropSetRot3(long handle, int propIndex, int inOffset);
        [AvidImport("ue", "actor_get_location")] public static extern int ActorGetLocation(long handle, int outOffset);
        [AvidImport("ue", "actor_set_location")] public static extern int ActorSetLocation(long handle, int inOffset);
        [AvidImport("ue", "actor_get_rotation")] public static extern int ActorGetRotation(long handle, int outOffset);
        [AvidImport("ue", "actor_set_rotation")] public static extern int ActorSetRotation(long handle, int inOffset);
        [AvidImport("ue", "batch_read_locations")] public static extern int BatchReadLocations(int handlesOffset, int outVecsOffset, int count);
        [AvidImport("ue", "batch_write_locations")] public static extern int BatchWriteLocations(int handlesOffset, int inVecsOffset, int count);
        [AvidImport("ue", "object_get_name")] public static extern int ObjectGetName(long handle, int outOffset, int maxChars);
        [AvidImport("ue", "log_info")] public static extern void LogInfo(int inOffset, int charCount);
        [AvidImport("ue", "reflect_resolve_func")] public static extern int ReflectResolveFunc(int classOff, int classLen, int funcOff, int funcLen);
        [AvidImport("ue", "reflect_resolve_prop")] public static extern int ReflectResolveProp(int classOff, int classLen, int propOff, int propLen);
        [AvidImport("ue", "reflect_invoke")] public static extern int ReflectInvoke(long handle, int funcToken, int argsOff, int outOff);
        [AvidImport("ue", "reflect_get_prop")] public static extern int ReflectGetProp(long handle, int propToken, int outOff, int maxBytes);
        [AvidImport("ue", "reflect_set_prop")] public static extern int ReflectSetProp(long handle, int propToken, int inOff, int byteLen);
        [AvidImport("ue", "reflect_array_len")] public static extern int ReflectArrayLen(long handle, int propToken);
        [AvidImport("ue", "reflect_array_clear")] public static extern int ReflectArrayClear(long handle, int propToken);
        [AvidImport("ue", "reflect_array_get")] public static extern int ReflectArrayGet(long handle, int propToken, int index, int outOff, int maxBytes);
        [AvidImport("ue", "reflect_array_add")] public static extern int ReflectArrayAdd(long handle, int propToken, int inOff, int byteLen);

        public static string ReadPropString(long handle, int propIndex)
        {
            int len = PropGetStr(handle, propIndex, UeScratch.HostOffset, 1024);
            return len <= 0 ? "" : UeScratch.ReadStringUtf16(UeScratch.HostOffset, len);
        }

        public static void WritePropString(long handle, int propIndex, string value)
        {
            int len = UeScratch.WriteStringUtf16(UeScratch.HostOffset, value);
            PropSetStr(handle, propIndex, UeScratch.HostOffset, len);
        }

        public static FVector ReadPropVector(long handle, int propIndex)
        {
            PropGetVec3(handle, propIndex, UeScratch.HostOffset);
            return UeScratch.ReadVector(UeScratch.HostOffset);
        }

        public static void WritePropVector(long handle, int propIndex, FVector value)
        {
            UeScratch.WriteVector(UeScratch.HostOffset, value);
            PropSetVec3(handle, propIndex, UeScratch.HostOffset);
        }

        public static FRotator ReadPropRotator(long handle, int propIndex)
        {
            PropGetRot3(handle, propIndex, UeScratch.HostOffset);
            return UeScratch.ReadRotator(UeScratch.HostOffset);
        }

        public static void WritePropRotator(long handle, int propIndex, FRotator value)
        {
            UeScratch.WriteRotator(UeScratch.HostOffset, value);
            PropSetRot3(handle, propIndex, UeScratch.HostOffset);
        }
    }

    public static class DebugHost
    {
        [AvidImport("debug", "enter")] public static extern void Enter(int methodId);
        [AvidImport("debug", "step")] public static extern void Step(int methodId, int line, int column);
        [AvidImport("debug", "exit")] public static extern void Exit(int methodId);
    }

    public class AvidObject
    {
        public long NativeHandle;

        public string GetName()
        {
            int len = UeHost.ObjectGetName(NativeHandle, UeScratch.HostOffset, 512);
            return len <= 0 ? "" : UeScratch.ReadStringUtf16(UeScratch.HostOffset, len);
        }

        public static void Log(string message)
        {
            int len = UeScratch.WriteStringUtf16(UeScratch.HostOffset, message);
            UeHost.LogInfo(UeScratch.HostOffset, len);
        }
    }

    public class AvidActor : AvidObject
    {
        private System.Threading.CancellationTokenSource _destroyCts;

        public System.Threading.CancellationToken DestroyCancellationToken
        {
            get
            {
                if (_destroyCts == null) _destroyCts = new System.Threading.CancellationTokenSource();
                return _destroyCts.Token;
            }
        }

        public void __CancelDestroyToken()
        {
            if (_destroyCts != null) _destroyCts.Cancel();
        }

        public virtual void BeginPlay() { }
        public virtual void Tick(float deltaSeconds) { }
        public virtual void EndPlay() { }

        public FVector GetActorLocation()
        {
            UeHost.ActorGetLocation(NativeHandle, UeScratch.HostOffset);
            return UeScratch.ReadVector(UeScratch.HostOffset);
        }

        public bool SetActorLocation(FVector location)
        {
            UeScratch.WriteVector(UeScratch.HostOffset, location);
            return UeHost.ActorSetLocation(NativeHandle, UeScratch.HostOffset) != 0;
        }

        public FRotator GetActorRotation()
        {
            UeHost.ActorGetRotation(NativeHandle, UeScratch.HostOffset);
            return UeScratch.ReadRotator(UeScratch.HostOffset);
        }

        public bool SetActorRotation(FRotator rotation)
        {
            UeScratch.WriteRotator(UeScratch.HostOffset, rotation);
            return UeHost.ActorSetRotation(NativeHandle, UeScratch.HostOffset) != 0;
        }
    }

    public struct FGameplayTag
    {
        public string TagName;
        public FGameplayTag(string tagName) { TagName = tagName; }
    }

    public struct FHitResult
    {
        public bool BlockingHit;
        public float Distance;
        public FVector ImpactPoint;
        public FVector ImpactNormal;
        public string BoneName;
        public long HitActorHandle;
    }

    /// <summary>
    /// Generalized O(1) cached UE reflection bridge: zero manual per-API wrappers, zero manual Release().
    /// Scratch buffer regions: [0..4095] transient host/resolve, [32768..49151] reflect args, [49152..65535] reflect out.
    /// </summary>
    public static class UeReflect
    {
        public const int ArgsOffset = 32768;
        public const int OutOffset = 49152;
        public const int MaxOutBytes = 16384;

        public static int ResolveFunction(string className, string funcName)
        {
            int cLen = UeScratch.WriteStringUtf16(0, className);
            int fOff = 1024;
            int fLen = UeScratch.WriteStringUtf16(fOff, funcName);
            return UeHost.ReflectResolveFunc(0, cLen, fOff, fLen);
        }

        public static int ResolveProperty(string className, string propName)
        {
            int cLen = UeScratch.WriteStringUtf16(0, className);
            int pOff = 1024;
            int pLen = UeScratch.WriteStringUtf16(pOff, propName);
            return UeHost.ReflectResolveProp(0, cLen, pOff, pLen);
        }

        public static int WriteLenPrefixedString(int offset, string value)
        {
            int len = UeScratch.WriteStringUtf16(offset + 4, value);
            UeScratch.WriteI32(offset, len);
            return 4 + (len << 1);
        }

        public static string ReadLenPrefixedString(int offset, out int nextOffset)
        {
            int len = UeScratch.ReadI32(offset);
            string s = len <= 0 ? "" : UeScratch.ReadStringUtf16(offset + 4, len);
            nextOffset = offset + 4 + (len << 1);
            return s;
        }

        public static FHitResult ReadHitResult(int offset)
        {
            FHitResult hr = new FHitResult();
            hr.BlockingHit = UeScratch.ReadI32(offset) != 0;
            hr.Distance = UeScratch.ReadF32(offset + 4);
            hr.ImpactPoint = UeScratch.ReadVector(offset + 8);
            hr.ImpactNormal = UeScratch.ReadVector(offset + 32);
            hr.HitActorHandle = UeScratch.ReadI64(offset + 56);
            int nextOff;
            hr.BoneName = ReadLenPrefixedString(offset + 64, out nextOff);
            return hr;
        }

        public static int WriteHitResult(int offset, FHitResult hr)
        {
            UeScratch.WriteI32(offset, hr.BlockingHit ? 1 : 0);
            UeScratch.WriteF32(offset + 4, hr.Distance);
            UeScratch.WriteVector(offset + 8, hr.ImpactPoint);
            UeScratch.WriteVector(offset + 32, hr.ImpactNormal);
            UeScratch.WriteI64(offset + 56, hr.HitActorHandle);
            int strBytes = WriteLenPrefixedString(offset + 64, hr.BoneName);
            return 64 + strBytes;
        }

        public static FHitResult GetHitResultProperty(long objHandle, int propToken)
        {
            int bytes = UeHost.ReflectGetProp(objHandle, propToken, OutOffset, MaxOutBytes);
            return bytes >= 68 ? ReadHitResult(OutOffset) : new FHitResult();
        }

        public static bool SetHitResultProperty(long objHandle, int propToken, FHitResult value)
        {
            int bytes = WriteHitResult(ArgsOffset, value);
            return UeHost.ReflectSetProp(objHandle, propToken, ArgsOffset, bytes) != 0;
        }

        public static int ArrayLength(long objHandle, int propToken) => UeHost.ReflectArrayLen(objHandle, propToken);
        public static bool ArrayClear(long objHandle, int propToken) => UeHost.ReflectArrayClear(objHandle, propToken) != 0;

        public static bool ArrayAddString(long objHandle, int propToken, string value)
        {
            int bytes = WriteLenPrefixedString(ArgsOffset, value);
            return UeHost.ReflectArrayAdd(objHandle, propToken, ArgsOffset, bytes) != 0;
        }

        public static string ArrayGetString(long objHandle, int propToken, int index)
        {
            int bytes = UeHost.ReflectArrayGet(objHandle, propToken, index, OutOffset, MaxOutBytes);
            if (bytes < 4) return "";
            int nextOff;
            return ReadLenPrefixedString(OutOffset, out nextOff);
        }

        public static bool ArrayAddObjectHandle(long objHandle, int propToken, long itemHandle)
        {
            UeScratch.WriteI64(ArgsOffset, itemHandle);
            return UeHost.ReflectArrayAdd(objHandle, propToken, ArgsOffset, 8) != 0;
        }

        public static long ArrayGetObjectHandle(long objHandle, int propToken, int index)
        {
            int bytes = UeHost.ReflectArrayGet(objHandle, propToken, index, OutOffset, MaxOutBytes);
            return bytes >= 8 ? UeScratch.ReadI64(OutOffset) : 0L;
        }
    }

    public class AvidActorComponent : AvidObject
    {
    }

    internal sealed class PendingTimer
    {
        public int RemainingTicks;
        public float RemainingSeconds;
        public bool UseSeconds;
        public System.Threading.Tasks.Task Task;
        public System.Threading.CancellationToken Token;
    }

    public static class AvidScheduler
    {
        private static System.Collections.Generic.List<PendingTimer> _timers;

        public static System.Threading.Tasks.Task DelayTicks(int ticks, System.Threading.CancellationToken token = default)
        {
            System.Threading.Tasks.Task task = new System.Threading.Tasks.Task();
            if (token.IsCancellationRequested)
            {
                task.Fault(new System.OperationCanceledException(token));
                return task;
            }
            if (ticks <= 0)
            {
                task.Complete();
                return task;
            }
            PendingTimer entry = new PendingTimer();
            entry.RemainingTicks = ticks;
            entry.UseSeconds = false;
            entry.Task = task;
            entry.Token = token;
            token.Register(() =>
            {
                if (!task.IsCompleted)
                {
                    task.Fault(new System.OperationCanceledException(token));
                }
            });
            if (_timers == null)
            {
                _timers = new System.Collections.Generic.List<PendingTimer>();
            }
            _timers.Add(entry);
            return task;
        }

        public static System.Threading.Tasks.Task DelaySeconds(float seconds, System.Threading.CancellationToken token = default)
        {
            System.Threading.Tasks.Task task = new System.Threading.Tasks.Task();
            if (token.IsCancellationRequested)
            {
                task.Fault(new System.OperationCanceledException(token));
                return task;
            }
            if (seconds <= 0.0f)
            {
                task.Complete();
                return task;
            }
            PendingTimer entry = new PendingTimer();
            entry.RemainingSeconds = seconds;
            entry.UseSeconds = true;
            entry.Task = task;
            entry.Token = token;
            token.Register(() =>
            {
                if (!task.IsCompleted)
                {
                    task.Fault(new System.OperationCanceledException(token));
                }
            });
            if (_timers == null)
            {
                _timers = new System.Collections.Generic.List<PendingTimer>();
            }
            _timers.Add(entry);
            return task;
        }

        public static int PumpTick() => PumpFrame(0.016666668f);

        public static int PumpFrame(float deltaSeconds)
        {
            if (_timers == null || _timers.Count == 0) return 0;
            System.Collections.Generic.List<PendingTimer> current = _timers;
            _timers = new System.Collections.Generic.List<PendingTimer>();
            int completed = 0;
            int n = current.Count;
            for (int i = 0; i < n; i++)
            {
                PendingTimer entry = current[i];
                if (entry.Task.IsCompleted) continue;
                if (entry.Token.IsCancellationRequested)
                {
                    entry.Task.Fault(new System.OperationCanceledException(entry.Token));
                    completed = completed + 1;
                    continue;
                }
                bool ready = false;
                if (entry.UseSeconds)
                {
                    entry.RemainingSeconds = entry.RemainingSeconds - deltaSeconds;
                    ready = entry.RemainingSeconds <= 0.0f;
                }
                else
                {
                    entry.RemainingTicks = entry.RemainingTicks - 1;
                    ready = entry.RemainingTicks <= 0;
                }
                if (ready)
                {
                    entry.Task.Complete();
                    completed = completed + 1;
                }
                else
                {
                    _timers.Add(entry);
                }
            }
            return completed;
        }

        public static int PendingCount => _timers == null ? 0 : _timers.Count;
    }
}
""";
}
