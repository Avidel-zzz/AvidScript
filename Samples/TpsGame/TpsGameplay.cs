using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using AvidScript;

namespace TpsGame
{
    /// <summary>
    /// Real playable TPS Enemy Actor written in idiomatic C# 12 on AvidScript 2.1:
    /// - [UClass] / [UProperty] / [UFunction] dynamically registered in UE 5.8 (zero C++ recompile)
    /// - BeginPlay / Tick(float dt) / EndPlay automatically driven by UAvidScriptWorldSubsystem
    /// - 64-bit LWC FVector chase AI + async burn-over-time coroutine bound to DestroyCancellationToken
    /// </summary>
    [UClass(Blueprintable = true)]
    public class AAvidTpsEnemy : AvidActor
    {
        private static Dictionary<long, AAvidTpsEnemy> _enemies;
        public static long PlayerHandle;
        public static int BurnTicksApplied;
        public static int BurnCancelledCount;
        public static int EndPlayCount;

        private float _pendingBurnDamage;

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
        public float Health { get; set; }

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
        public float Armor { get; set; }

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Movement")]
        public float MoveSpeed { get; set; }

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Identity")]
        public string UnitName { get; set; }

        public static void ResetStaticCounters()
        {
            _enemies = new Dictionary<long, AAvidTpsEnemy>();
            PlayerHandle = 0L;
            BurnTicksApplied = 0;
            BurnCancelledCount = 0;
            EndPlayCount = 0;
        }

        public static AAvidTpsEnemy FindByHandle(long handle)
        {
            if (_enemies == null) return null;
            return _enemies.TryGetValue(handle, out AAvidTpsEnemy found) ? found : null;
        }

        public override void BeginPlay()
        {
            if (_enemies == null) _enemies = new Dictionary<long, AAvidTpsEnemy>();
            _enemies[NativeHandle] = this;
            if (Health <= 0.0f) Health = 100.0f;
            if (Armor <= 0.0f) Armor = 0.20f;
            if (MoveSpeed <= 0.0f) MoveSpeed = 200.0f;
            if (UnitName == null || UnitName.Length == 0) UnitName = "Drone";
        }

        public override void Tick(float deltaSeconds)
        {
            if (_pendingBurnDamage > 0.0f)
            {
                float nextHp = Health - _pendingBurnDamage;
                _pendingBurnDamage = 0.0f;
                Health = nextHp > 0.0f ? nextHp : 0.0f;
                if (Health <= 0.0f)
                {
                    UeHost.PropSetF32(NativeHandle, 0, 0.0f);
                    DestroyActor();
                    return;
                }
            }

            if (PlayerHandle == 0L) return;

            FVector myLoc = GetActorLocation();
            FVector playerLoc = new FVector(
                UeHost.ActorGetLocX(PlayerHandle),
                UeHost.ActorGetLocY(PlayerHandle),
                UeHost.ActorGetLocZ(PlayerHandle));
            FVector toPlayer = playerLoc - myLoc;
            double dist = toPlayer.Length();
            if (dist > 100.0)
            {
                FVector step = toPlayer.GetSafeNormal() * ((double)MoveSpeed * (double)deltaSeconds);
                AddActorWorldOffset(step, false);
            }
        }

        public override void EndPlay()
        {
            EndPlayCount = EndPlayCount + 1;
            if (_enemies != null) _enemies.Remove(NativeHandle);
        }

        /// <summary>
        /// Direct OOP combat hit invoked from AAvidTpsPlayer.FireWeapon after a real UE LineTraceSingle hit.
        /// </summary>
        public float ApplyDirectHit(float rawDamage, float burnDps, int burnTicks, out float effectiveDamage)
        {
            float currentHp = UeHost.PropGetF32(NativeHandle, 0);
            float armor = UeHost.PropGetF32(NativeHandle, 1);
            float mitigation = 1.0f - MathF.Clamp(armor, 0.0f, 0.8f);
            effectiveDamage = MathF.Max(1.0f, rawDamage * mitigation);

            float nextHp = currentHp - effectiveDamage;
            if (nextHp < 0.0f) nextHp = 0.0f;
            Health = nextHp;
            UeHost.PropSetF32(NativeHandle, 0, nextHp);

            if (nextHp <= 0.0f)
            {
                DestroyActor();
                return 0.0f;
            }

            if (burnTicks > 0 && burnDps > 0.0f)
            {
                ApplyBurnOverTimeAsync(burnDps, burnTicks);
            }
            return nextHp;
        }

        private async void ApplyBurnOverTimeAsync(float dps, int ticks)
        {
            try
            {
                for (int i = 0; i < ticks; i++)
                {
                    await AvidScheduler.DelaySeconds(0.10f, DestroyCancellationToken);
                    BurnTicksApplied = BurnTicksApplied + 1;
                    _pendingBurnDamage = _pendingBurnDamage + dps;
                }
            }
            catch (OperationCanceledException)
            {
                BurnCancelledCount = BurnCancelledCount + 1;
            }
        }
    }

    /// <summary>
    /// Playable TPS Player Actor written in idiomatic C# 12:
    /// - Dictionary&lt;string, float&gt; weapon configs &amp; HashSet&lt;string&gt; hit weapon tracking
    /// - UeWorld.SpawnActor + UeEvents.BindMulticast("OnDestroyed", ...) for UE-to-C# kill feed callbacks
    /// - Real UE 5.8 Physics LineTraceSingleByChannel + C# 12 interpolated HUD messages
    /// </summary>
    [UClass(Blueprintable = true)]
    public class AAvidTpsPlayer : AvidActor
    {
        private Dictionary<string, float> _weaponDamage;
        private Dictionary<string, float> _weaponBurnDps;
        private Dictionary<string, int> _weaponBurnTicks;
        private HashSet<string> _weaponsUsedOnHits;
        private string _lastHitUnitName;
        private float _lastEffectiveDamage;

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Score")]
        public int KillCount { get; set; }

        [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "HUD")]
        public string LastHudMessage { get; set; }

        private void EnsureWeaponTables()
        {
            if (_weaponDamage != null) return;
            _weaponDamage = new Dictionary<string, float>();
            _weaponDamage["Rifle"] = 35.0f;
            _weaponDamage["Shotgun"] = 80.0f;

            _weaponBurnDps = new Dictionary<string, float>();
            _weaponBurnDps["Rifle"] = 10.0f;
            _weaponBurnDps["Shotgun"] = 0.0f;

            _weaponBurnTicks = new Dictionary<string, int>();
            _weaponBurnTicks["Rifle"] = 5;
            _weaponBurnTicks["Shotgun"] = 0;

            _weaponsUsedOnHits = new HashSet<string>();
        }

        public override void BeginPlay()
        {
            EnsureWeaponTables();
            AAvidTpsEnemy.ResetStaticCounters();
            AAvidTpsEnemy.PlayerHandle = NativeHandle;
            LastHudMessage = "READY";
        }

        [UFunction(BlueprintCallable = true, Category = "Combat")]
        public long SpawnEnemyAt(double x, double y, double z)
        {
            EnsureWeaponTables();
            long world = GetWorldHandle();
            long enemyHandle = UeWorld.SpawnActor(world, "AAvidTpsEnemy", new FVector(x, y, z), FRotator.Zero);
            if (enemyHandle != 0L)
            {
                UeEvents.BindMulticast(enemyHandle, "OnDestroyed", (target, payload) =>
                {
                    KillCount = KillCount + 1;
                    string unit = (_lastHitUnitName != null && _lastHitUnitName.Length > 0) ? _lastHitUnitName : "Enemy";
                    LastHudMessage = $"KILL {unit} dmg={_lastEffectiveDamage:F1} kills={KillCount} weapons={_weaponsUsedOnHits.Count}";
                });
            }
            return enemyHandle;
        }

        [UFunction(BlueprintCallable = true, Category = "Combat")]
        public float FireWeapon(string weaponName, FVector aimDir)
        {
            EnsureWeaponTables();
            if (!_weaponDamage.TryGetValue(weaponName, out float rawDmg))
            {
                return -1.0f;
            }

            FVector start = GetActorLocation();
            FVector end = start + aimDir.GetSafeNormal() * 2000.0;
            if (!UeWorld.LineTraceSingle(GetWorldHandle(), start, end, out FHitResult hit, UeWorld.ECC_Visibility, NativeHandle))
            {
                LastHudMessage = $"MISS {weaponName}";
                return -1.0f;
            }

            AAvidTpsEnemy enemy = AAvidTpsEnemy.FindByHandle(hit.HitActorHandle);
            if (enemy == null)
            {
                return -2.0f;
            }

            _weaponsUsedOnHits.Add(weaponName);
            _lastHitUnitName = UeHost.ReadPropString(hit.HitActorHandle, 3);
            if (_lastHitUnitName == null || _lastHitUnitName.Length == 0) _lastHitUnitName = "Drone";

            float burnDps = _weaponBurnDps.TryGetValue(weaponName, out float bd) ? bd : 0.0f;
            int burnTicks = _weaponBurnTicks.TryGetValue(weaponName, out int bt) ? bt : 0;

            float remainingHp = enemy.ApplyDirectHit(rawDmg, burnDps, burnTicks, out float effDmg);
            _lastEffectiveDamage = effDmg;
            if (remainingHp > 0.0f)
            {
                LastHudMessage = $"HIT {_lastHitUnitName} dmg={effDmg:F1} hp={remainingHp:F1}";
            }
            else
            {
                // OnDestroyed multicast delegate already incremented KillCount and formatted the KILL HUD message;
                // refresh with exact final effectiveDamage in case delegate fired before field assignment.
                LastHudMessage = $"KILL {_lastHitUnitName} dmg={effDmg:F1} kills={KillCount} weapons={_weaponsUsedOnHits.Count}";
            }
            return remainingHp;
        }

        [UFunction(BlueprintCallable = true, Category = "Telemetry")]
        public int ReadTelemetryCode()
        {
            // Packs BurnTicksApplied (x100) + BurnCancelledCount (x10) + EndPlayCount
            return AAvidTpsEnemy.BurnTicksApplied * 100
                + AAvidTpsEnemy.BurnCancelledCount * 10
                + AAvidTpsEnemy.EndPlayCount;
        }
    }
}
