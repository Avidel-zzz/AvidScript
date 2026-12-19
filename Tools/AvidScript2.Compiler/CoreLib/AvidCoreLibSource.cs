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
        public static string Concat(string a, string b, string c, string d) => Concat(Concat(a, b), Concat(c, d));
        public static string Concat(object a, object b) => Concat(a == null ? "" : a.ToString(), b == null ? "" : b.ToString());
        public static string Concat(params string[] values)
        {
            if (values == null || values.Length == 0) return "";
            var sb = new System.Text.StringBuilder();
            for (int i = 0; i < values.Length; i++) sb.Append(values[i]);
            return sb.ToString();
        }
        public static extern bool Equals(string a, string b);
        public static extern string FromChars(char[] chars, int start, int length);
        public static bool IsNullOrEmpty(string value) => value == null || value.Length == 0;
        public static bool operator ==(string a, string b) => Equals(a, b);
        public static bool operator !=(string a, string b) => !Equals(a, b);
        public override bool Equals(object obj) => obj is string s && Equals(this, s);
        public override int GetHashCode()
        {
            uint h = 2166136261u;
            int n = Length;
            for (int i = 0; i < n; i++)
            {
                h ^= (uint)this[i];
                h *= 16777619u;
            }
            return (int)h;
        }
        public string Substring(int start, int length)
        {
            if (start < 0 || length < 0 || start + length > Length) throw new IndexOutOfRangeException();
            if (length == 0) return "";
            char[] buf = new char[length];
            for (int i = 0; i < length; i++) buf[i] = this[start + i];
            return FromChars(buf, 0, length);
        }
        public string Substring(int start) => Substring(start, Length - start);
        public int IndexOf(char c)
        {
            int n = Length;
            for (int i = 0; i < n; i++) if (this[i] == c) return i;
            return -1;
        }
        public int IndexOf(string value)
        {
            if (value == null) return -1;
            int vLen = value.Length;
            if (vLen == 0) return 0;
            int limit = Length - vLen;
            for (int i = 0; i <= limit; i++)
            {
                bool match = true;
                for (int j = 0; j < vLen; j++)
                {
                    if (this[i + j] != value[j]) { match = false; break; }
                }
                if (match) return i;
            }
            return -1;
        }
        public bool Contains(string value) => IndexOf(value) >= 0;
        public bool StartsWith(string prefix)
        {
            if (prefix == null || prefix.Length > Length) return false;
            for (int i = 0; i < prefix.Length; i++) if (this[i] != prefix[i]) return false;
            return true;
        }
        public bool EndsWith(string suffix)
        {
            if (suffix == null || suffix.Length > Length) return false;
            int offset = Length - suffix.Length;
            for (int i = 0; i < suffix.Length; i++) if (this[offset + i] != suffix[i]) return false;
            return true;
        }
        public override string ToString() => this;
    }

    public static class Math
    {
        public const double PI = 3.14159265358979323846;
        public const double Tau = 6.28318530717958647692;
        public const double E = 2.71828182845904523536;

        public static extern double Abs(double value);
        public static extern double Sqrt(double value);
        public static extern double Floor(double value);
        public static extern double Ceiling(double value);
        public static extern double Round(double value);
        public static extern double Truncate(double value);

        public static int Abs(int value) => value < 0 ? -value : value;
        public static long Abs(long value) => value < 0 ? -value : value;
        public static float Abs(float value) => MathF.Abs(value);
        public static int Min(int a, int b) => a < b ? a : b;
        public static int Max(int a, int b) => a > b ? a : b;
        public static long Min(long a, long b) => a < b ? a : b;
        public static long Max(long a, long b) => a > b ? a : b;
        public static float Min(float a, float b) => a < b ? a : b;
        public static float Max(float a, float b) => a > b ? a : b;
        public static double Min(double a, double b) => a < b ? a : b;
        public static double Max(double a, double b) => a > b ? a : b;
        public static int Clamp(int v, int min, int max) => v < min ? min : (v > max ? max : v);
        public static float Clamp(float v, float min, float max) => v < min ? min : (v > max ? max : v);
        public static double Clamp(double v, double min, double max) => v < min ? min : (v > max ? max : v);
        public static int Sign(double v) => v < 0.0 ? -1 : (v > 0.0 ? 1 : 0);

        public static double Sin(double x)
        {
            double k = Floor((x + PI) / Tau);
            x -= k * Tau;
            if (x > PI * 0.5) x = PI - x;
            else if (x < -PI * 0.5) x = -PI - x;
            double x2 = x * x;
            return x * (1.0 - x2 * (1.0 / 6.0 - x2 * (1.0 / 120.0 - x2 * (1.0 / 5040.0 - x2 * (1.0 / 362880.0 - x2 / 39916800.0)))));
        }

        public static double Cos(double x) => Sin(x + PI * 0.5);
        public static double Tan(double x) => Sin(x) / Cos(x);

        public static double Atan(double x)
        {
            bool neg = x < 0.0;
            if (neg) x = -x;
            bool inv = x > 1.0;
            if (inv) x = 1.0 / x;
            // Range-reduce to |x| <= tan(pi/12) for fast minimax convergence
            double res;
            if (x > 0.2679491924311227)
            {
                double t = (x * 1.7320508075688772 - 1.0) / (1.7320508075688772 + x);
                double t2 = t * t;
                res = (PI / 6.0) + t * (1.0 - t2 * (1.0 / 3.0 - t2 * (1.0 / 5.0 - t2 * (1.0 / 7.0 - t2 / 9.0))));
            }
            else
            {
                double x2 = x * x;
                res = x * (1.0 - x2 * (1.0 / 3.0 - x2 * (1.0 / 5.0 - x2 * (1.0 / 7.0 - x2 / 9.0))));
            }
            if (inv) res = PI * 0.5 - res;
            return neg ? -res : res;
        }

        public static double Atan2(double y, double x)
        {
            if (x > 0.0) return Atan(y / x);
            if (x < 0.0 && y >= 0.0) return Atan(y / x) + PI;
            if (x < 0.0 && y < 0.0) return Atan(y / x) - PI;
            if (y > 0.0) return PI * 0.5;
            if (y < 0.0) return -PI * 0.5;
            return 0.0;
        }

        public static double Asin(double x) => Atan2(x, Sqrt(Max(0.0, 1.0 - x * x)));
        public static double Acos(double x) => PI * 0.5 - Asin(x);

        public static double Exp(double x)
        {
            // e^x = 2^k * e^r with |r| <= ln(2)/2
            const double Ln2 = 0.6931471805599453;
            int k = (int)Round(x / Ln2);
            double r = x - k * Ln2;
            double term = 1.0;
            double sum = 1.0;
            for (int i = 1; i <= 12; i++)
            {
                term = term * r / i;
                sum += term;
            }
            if (k >= 0) { for (int i = 0; i < k; i++) sum *= 2.0; }
            else { for (int i = 0; i < -k; i++) sum *= 0.5; }
            return sum;
        }

        public static double Log(double x)
        {
            if (x <= 0.0) return 0.0;
            const double Ln2 = 0.6931471805599453;
            int k = 0;
            while (x >= 2.0) { x *= 0.5; k++; }
            while (x < 0.5) { x *= 2.0; k--; }
            double t = (x - 1.0) / (x + 1.0);
            double t2 = t * t;
            double p = t;
            double sum = 0.0;
            for (int i = 1; i <= 15; i += 2)
            {
                sum += p / i;
                p *= t2;
            }
            return 2.0 * sum + k * Ln2;
        }

        public static double Pow(double x, double y)
        {
            if (y == 0.0) return 1.0;
            if (x == 0.0) return 0.0;
            return Exp(y * Log(x));
        }
    }

    public static class MathF
    {
        public const float PI = 3.14159265f;
        public const float Tau = 6.28318530f;

        public static extern float Abs(float value);
        public static extern float Sqrt(float value);
        public static extern float Floor(float value);
        public static extern float Ceiling(float value);
        public static extern float Round(float value);
        public static extern float Truncate(float value);

        public static float Min(float a, float b) => a < b ? a : b;
        public static float Max(float a, float b) => a > b ? a : b;
        public static float Clamp(float v, float min, float max) => v < min ? min : (v > max ? max : v);
        public static float Lerp(float a, float b, float t) => a + (b - a) * t;
        public static float Sin(float x) => (float)Math.Sin(x);
        public static float Cos(float x) => (float)Math.Cos(x);
        public static float Tan(float x) => (float)Math.Tan(x);
        public static float Atan(float x) => (float)Math.Atan(x);
        public static float Atan2(float y, float x) => (float)Math.Atan2(y, x);
        public static float Asin(float x) => (float)Math.Asin(x);
        public static float Acos(float x) => (float)Math.Acos(x);
        public static float Pow(float x, float y) => (float)Math.Pow(x, y);
        public static float Exp(float x) => (float)Math.Exp(x);
        public static float Log(float x) => (float)Math.Log(x);
    }

    public sealed class Random
    {
        private uint _state;
        public Random() { _state = 2463534242u; }
        public Random(int seed)
        {
            _state = (uint)seed;
            if (_state == 0u) _state = 2463534242u;
        }
        private uint NextU32()
        {
            uint x = _state;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            _state = x;
            return x;
        }
        public int Next() => (int)(NextU32() & 0x7FFFFFFFu);
        public int Next(int maxValue) => maxValue <= 0 ? 0 : (int)(NextU32() % (uint)maxValue);
        public int Next(int minValue, int maxValue) => maxValue <= minValue ? minValue : minValue + Next(maxValue - minValue);
        public double NextDouble() => (NextU32() & 0x7FFFFFFFu) * (1.0 / 2147483648.0);
        public float NextSingle() => (float)NextDouble();
    }

    public abstract class Array : Object
    {
        public extern int Length { get; }
    }

    public abstract class Delegate : Object { }
    public abstract class MulticastDelegate : Delegate { }

    public delegate void Action();
    public delegate void Action<in T>(T arg);
    public delegate void Action<in T1, in T2>(T1 arg1, T2 arg2);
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

        public bool Contains(T item) => IndexOf(item) >= 0;

        public int IndexOf(T item)
        {
            for (int i = 0; i < _count; i++)
            {
                if (EqualityComparer<T>.DefaultEquals(_items[i], item)) return i;
            }
            return -1;
        }

        public bool Remove(T item)
        {
            int idx = IndexOf(item);
            if (idx < 0) return false;
            RemoveAt(idx);
            return true;
        }

        public void RemoveAt(int index)
        {
            if (index < 0 || index >= _count) throw new IndexOutOfRangeException();
            for (int i = index; i < _count - 1; i++) _items[i] = _items[i + 1];
            _count = _count - 1;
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

    public struct KeyValuePair<TKey, TValue>
    {
        public TKey Key { get; }
        public TValue Value { get; }
        public KeyValuePair(TKey key, TValue value) { Key = key; Value = value; }
    }

    public static class EqualityComparer<T>
    {
        public static int DefaultHashCode(T value)
        {
            object o = value;
            if (o == null) return 0;
            if (o is string s) return s.GetHashCode();
            if (o is int iv) return iv;
            if (o is long lv) return (int)(lv ^ (lv >> 32));
            if (o is uint uv) return (int)uv;
            if (o is ulong ulv) return (int)(ulv ^ (ulv >> 32));
            if (o is bool bv) return bv ? 1 : 0;
            if (o is char cv) return (int)cv;
            return o.GetHashCode();
        }

        public static bool DefaultEquals(T a, T b)
        {
            object oa = a;
            object ob = b;
            if (oa == ob) return true;
            if (oa == null || ob == null) return false;
            if (oa is string sa && ob is string sb) return string.Equals(sa, sb);
            if (oa is int ia && ob is int ib) return ia == ib;
            if (oa is long la && ob is long lb) return la == lb;
            if (oa is uint ua && ob is uint ub) return ua == ub;
            if (oa is ulong ula && ob is ulong ulb) return ula == ulb;
            if (oa is bool ba && ob is bool bb) return ba == bb;
            if (oa is char ca && ob is char cb) return ca == cb;
            return oa.Equals(ob);
        }
    }

    public class Dictionary<TKey, TValue>
    {
        private TKey[] _keys;
        private TValue[] _values;
        private int[] _hashes;
        private byte[] _states; // 0=empty, 1=occupied, 2=tombstone
        private int _count;
        private int _usedSlots;

        public Dictionary() : this(16) { }

        public Dictionary(int capacity)
        {
            int cap = 16;
            while (cap < capacity * 2) cap <<= 1;
            _keys = new TKey[cap];
            _values = new TValue[cap];
            _hashes = new int[cap];
            _states = new byte[cap];
            _count = 0;
            _usedSlots = 0;
        }

        public int Count => _count;

        public TValue this[TKey key]
        {
            get
            {
                if (TryGetValue(key, out TValue val)) return val;
                throw new InvalidOperationException("Key not found in Dictionary.");
            }
            set => Insert(key, value, overwrite: true);
        }

        public void Add(TKey key, TValue value)
        {
            if (!Insert(key, value, overwrite: false))
                throw new ArgumentException("Duplicate key in Dictionary.");
        }

        public bool ContainsKey(TKey key) => FindSlot(key, EqualityComparer<TKey>.DefaultHashCode(key)) >= 0;

        public bool TryGetValue(TKey key, out TValue value)
        {
            int slot = FindSlot(key, EqualityComparer<TKey>.DefaultHashCode(key));
            if (slot >= 0)
            {
                value = _values[slot];
                return true;
            }
            value = default;
            return false;
        }

        public bool Remove(TKey key)
        {
            int slot = FindSlot(key, EqualityComparer<TKey>.DefaultHashCode(key));
            if (slot < 0) return false;
            _states[slot] = 2; // tombstone
            _count = _count - 1;
            return true;
        }

        public void Clear()
        {
            for (int i = 0; i < _states.Length; i++) _states[i] = 0;
            _count = 0;
            _usedSlots = 0;
        }

        public List<TKey> GetKeys()
        {
            var list = new List<TKey>(_count);
            for (int i = 0; i < _states.Length; i++)
            {
                if (_states[i] == 1) list.Add(_keys[i]);
            }
            return list;
        }

        private int FindSlot(TKey key, int hash)
        {
            int mask = _states.Length - 1;
            int idx = hash & mask;
            for (int probe = 0; probe < _states.Length; probe++)
            {
                byte st = _states[idx];
                if (st == 0) return -1;
                if (st == 1 && _hashes[idx] == hash && EqualityComparer<TKey>.DefaultEquals(_keys[idx], key))
                    return idx;
                idx = (idx + 1) & mask;
            }
            return -1;
        }

        private bool Insert(TKey key, TValue value, bool overwrite)
        {
            if (_usedSlots * 10 >= _states.Length * 7) Resize(_states.Length * 2);
            int hash = EqualityComparer<TKey>.DefaultHashCode(key);
            int mask = _states.Length - 1;
            int idx = hash & mask;
            int firstTombstone = -1;
            for (int probe = 0; probe < _states.Length; probe++)
            {
                byte st = _states[idx];
                if (st == 0)
                {
                    int target = firstTombstone >= 0 ? firstTombstone : idx;
                    _keys[target] = key;
                    _values[target] = value;
                    _hashes[target] = hash;
                    if (_states[target] == 0) _usedSlots = _usedSlots + 1;
                    _states[target] = 1;
                    _count = _count + 1;
                    return true;
                }
                if (st == 1 && _hashes[idx] == hash && EqualityComparer<TKey>.DefaultEquals(_keys[idx], key))
                {
                    if (!overwrite) return false;
                    _values[idx] = value;
                    return true;
                }
                if (st == 2 && firstTombstone < 0) firstTombstone = idx;
                idx = (idx + 1) & mask;
            }
            return false;
        }

        private void Resize(int newCap)
        {
            var oldKeys = _keys;
            var oldValues = _values;
            var oldStates = _states;
            _keys = new TKey[newCap];
            _values = new TValue[newCap];
            _hashes = new int[newCap];
            _states = new byte[newCap];
            _count = 0;
            _usedSlots = 0;
            for (int i = 0; i < oldStates.Length; i++)
            {
                if (oldStates[i] == 1) Insert(oldKeys[i], oldValues[i], overwrite: true);
            }
        }
    }

    public class HashSet<T>
    {
        private readonly Dictionary<T, byte> _map = new Dictionary<T, byte>();
        public int Count => _map.Count;
        public bool Add(T item)
        {
            if (_map.ContainsKey(item)) return false;
            _map[item] = 1;
            return true;
        }
        public bool Contains(T item) => _map.ContainsKey(item);
        public bool Remove(T item) => _map.Remove(item);
        public void Clear() => _map.Clear();
    }
}

namespace System.Text
{
    public sealed class StringBuilder
    {
        private char[] _buf;
        private int _len;

        public StringBuilder() : this(32) { }
        public StringBuilder(int capacity)
        {
            _buf = new char[capacity > 16 ? capacity : 16];
            _len = 0;
        }

        public int Length => _len;

        private void EnsureCapacity(int needed)
        {
            if (needed <= _buf.Length) return;
            int cap = _buf.Length * 2;
            while (cap < needed) cap *= 2;
            char[] next = new char[cap];
            for (int i = 0; i < _len; i++) next[i] = _buf[i];
            _buf = next;
        }

        public StringBuilder Append(char c)
        {
            EnsureCapacity(_len + 1);
            _buf[_len] = c;
            _len = _len + 1;
            return this;
        }

        public StringBuilder Append(string s)
        {
            if (s == null || s.Length == 0) return this;
            int n = s.Length;
            EnsureCapacity(_len + n);
            for (int i = 0; i < n; i++) _buf[_len + i] = s[i];
            _len = _len + n;
            return this;
        }

        public StringBuilder Append(bool value) => Append(value ? "True" : "False");

        public StringBuilder Append(int value) => Append((long)value);

        public StringBuilder Append(long value)
        {
            if (value == 0L) return Append('0');
            if (value < 0L)
            {
                Append('-');
                if (value == -9223372036854775808L) return Append("9223372036854775808");
                value = -value;
            }
            char[] digits = new char[24];
            int count = 0;
            while (value > 0L)
            {
                digits[count++] = (char)('0' + (int)(value % 10L));
                value /= 10L;
            }
            EnsureCapacity(_len + count);
            for (int i = count - 1; i >= 0; i--) _buf[_len++] = digits[i];
            return this;
        }

        public StringBuilder Append(double value) => AppendDouble(value, 3);
        public StringBuilder Append(float value) => AppendDouble((double)value, 2);

        public StringBuilder AppendDouble(double value, int decimals)
        {
            if (value < 0.0)
            {
                Append('-');
                value = -value;
            }
            double scale = 1.0;
            for (int i = 0; i < decimals; i++) scale *= 10.0;
            long scaled = (long)Math.Round(value * scale);
            long intPart = scaled / (long)scale;
            long fracPart = scaled % (long)scale;
            Append(intPart);
            if (decimals > 0)
            {
                Append('.');
                char[] fbuf = new char[decimals];
                for (int i = decimals - 1; i >= 0; i--)
                {
                    fbuf[i] = (char)('0' + (int)(fracPart % 10L));
                    fracPart /= 10L;
                }
                for (int i = 0; i < decimals; i++) Append(fbuf[i]);
            }
            return this;
        }

        public StringBuilder Append(object value)
        {
            if (value == null) return this;
            if (value is string s) return Append(s);
            if (value is int iv) return Append(iv);
            if (value is long lv) return Append(lv);
            if (value is float fv) return Append(fv);
            if (value is double dv) return Append(dv);
            if (value is bool bv) return Append(bv);
            if (value is char cv) return Append(cv);
            return Append(value.ToString());
        }

        public StringBuilder AppendLine(string s) => Append(s).Append('\n');
        public void Clear() { _len = 0; }
        public override string ToString() => _len == 0 ? "" : string.FromChars(_buf, 0, _len);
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
    [AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct)]
    public sealed class InterpolatedStringHandlerAttribute : Attribute { }

    [InterpolatedStringHandler]
    public struct DefaultInterpolatedStringHandler
    {
        private System.Text.StringBuilder _sb;

        public DefaultInterpolatedStringHandler(int literalLength, int formattedCount)
        {
            _sb = new System.Text.StringBuilder(literalLength + formattedCount * 8);
        }

        private System.Text.StringBuilder EnsureSb()
        {
            if (_sb == null) _sb = new System.Text.StringBuilder(32);
            return _sb;
        }

        public void AppendLiteral(string value) => EnsureSb().Append(value);
        public void AppendFormatted(string value) => EnsureSb().Append(value);
        public void AppendFormatted(int value) => EnsureSb().Append(value);
        public void AppendFormatted(long value) => EnsureSb().Append(value);
        public void AppendFormatted(float value) => EnsureSb().Append(value);
        public void AppendFormatted(double value) => EnsureSb().Append(value);
        public void AppendFormatted(bool value) => EnsureSb().Append(value);
        public void AppendFormatted(char value) => EnsureSb().Append(value);
        public void AppendFormatted<T>(T value) => EnsureSb().Append((object)value);
        public void AppendFormatted(float value, string format) => EnsureSb().AppendDouble((double)value, ParseDecimals(format, 2));
        public void AppendFormatted(double value, string format) => EnsureSb().AppendDouble(value, ParseDecimals(format, 2));

        private static int ParseDecimals(string fmt, int fallback)
        {
            if (fmt != null && fmt.Length == 2 && (fmt[0] == 'F' || fmt[0] == 'f'))
            {
                int d = fmt[1] - '0';
                if (d >= 0 && d <= 6) return d;
            }
            return fallback;
        }

        public string ToStringAndClear()
        {
            string res = _sb == null ? "" : _sb.ToString();
            if (_sb != null) _sb.Clear();
            return res;
        }
    }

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
        public bool Replicated { get; set; }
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
        public static FVector One => new FVector(1.0, 1.0, 1.0);
        public static FVector ForwardVector => new FVector(1.0, 0.0, 0.0);
        public static FVector RightVector => new FVector(0.0, 1.0, 0.0);
        public static FVector UpVector => new FVector(0.0, 0.0, 1.0);

        public double LengthSquared() => X * X + Y * Y + Z * Z;
        public double Length() => System.Math.Sqrt(X * X + Y * Y + Z * Z);
        public FVector GetSafeNormal()
        {
            double lenSq = LengthSquared();
            if (lenSq < 1e-12) return Zero;
            double inv = 1.0 / System.Math.Sqrt(lenSq);
            return new FVector(X * inv, Y * inv, Z * inv);
        }

        public static double Dot(FVector a, FVector b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        public static FVector Cross(FVector a, FVector b) => new FVector(
            a.Y * b.Z - a.Z * b.Y,
            a.Z * b.X - a.X * b.Z,
            a.X * b.Y - a.Y * b.X);
        public static double Distance(FVector a, FVector b) => (a - b).Length();
        public static FVector Lerp(FVector a, FVector b, double t) => new FVector(
            a.X + (b.X - a.X) * t,
            a.Y + (b.Y - a.Y) * t,
            a.Z + (b.Z - a.Z) * t);

        public static FVector operator +(FVector a, FVector b) => new FVector(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
        public static FVector operator -(FVector a, FVector b) => new FVector(a.X - b.X, a.Y - b.Y, a.Z - b.Z);
        public static FVector operator -(FVector v) => new FVector(-v.X, -v.Y, -v.Z);
        public static FVector operator *(FVector v, double s) => new FVector(v.X * s, v.Y * s, v.Z * s);
        public static FVector operator *(double s, FVector v) => new FVector(v.X * s, v.Y * s, v.Z * s);
        public static FVector operator /(FVector v, double s) => new FVector(v.X / s, v.Y / s, v.Z / s);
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

        public FVector ForwardVector()
        {
            const double Deg2Rad = System.Math.PI / 180.0;
            double cp = System.Math.Cos(Pitch * Deg2Rad);
            double sp = System.Math.Sin(Pitch * Deg2Rad);
            double cy = System.Math.Cos(Yaw * Deg2Rad);
            double sy = System.Math.Sin(Yaw * Deg2Rad);
            return new FVector(cp * cy, cp * sy, sp);
        }
    }

    public struct FQuat
    {
        public double X;
        public double Y;
        public double Z;
        public double W;

        public FQuat(double x, double y, double z, double w) { X = x; Y = y; Z = z; W = w; }
        public static FQuat Identity => new FQuat(0.0, 0.0, 0.0, 1.0);

        public FVector RotateVector(FVector v)
        {
            FVector qv = new FVector(X, Y, Z);
            FVector t = 2.0 * FVector.Cross(qv, v);
            return v + (W * t) + FVector.Cross(qv, t);
        }
    }

    public struct FTransform
    {
        public FQuat Rotation;
        public FVector Location;
        public FVector Scale3D;

        public FTransform(FQuat rotation, FVector location, FVector scale3D)
        {
            Rotation = rotation;
            Location = location;
            Scale3D = scale3D;
        }

        public static FTransform Identity => new FTransform(FQuat.Identity, FVector.Zero, FVector.One);

        public FVector TransformPosition(FVector p)
        {
            FVector scaled = new FVector(p.X * Scale3D.X, p.Y * Scale3D.Y, p.Z * Scale3D.Z);
            return Rotation.RotateVector(scaled) + Location;
        }
    }

    public struct FLinearColor
    {
        public float R;
        public float G;
        public float B;
        public float A;

        public FLinearColor(float r, float g, float b, float a = 1.0f) { R = r; G = g; B = b; A = a; }
        public static FLinearColor White => new FLinearColor(1f, 1f, 1f, 1f);
        public static FLinearColor Black => new FLinearColor(0f, 0f, 0f, 1f);
        public static FLinearColor Red => new FLinearColor(1f, 0f, 0f, 1f);
        public static FLinearColor Green => new FLinearColor(0f, 1f, 0f, 1f);
        public static FLinearColor Blue => new FLinearColor(0f, 0f, 1f, 1f);
        public static FLinearColor Lerp(FLinearColor a, FLinearColor b, float t)
            => new FLinearColor(a.R + (b.R - a.R) * t, a.G + (b.G - a.G) * t, a.B + (b.B - a.B) * t, a.A + (b.A - a.A) * t);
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

        public static FQuat ReadQuat(int byteOffset)
        {
            return new FQuat(ReadF64(byteOffset), ReadF64(byteOffset + 8), ReadF64(byteOffset + 16), ReadF64(byteOffset + 24));
        }

        public static void WriteQuat(int byteOffset, FQuat q)
        {
            WriteF64(byteOffset, q.X);
            WriteF64(byteOffset + 8, q.Y);
            WriteF64(byteOffset + 16, q.Z);
            WriteF64(byteOffset + 24, q.W);
        }

        public static FTransform ReadTransform(int byteOffset)
        {
            return new FTransform(ReadQuat(byteOffset), ReadVector(byteOffset + 32), ReadVector(byteOffset + 56));
        }

        public static void WriteTransform(int byteOffset, FTransform xf)
        {
            WriteQuat(byteOffset, xf.Rotation);
            WriteVector(byteOffset + 32, xf.Location);
            WriteVector(byteOffset + 56, xf.Scale3D);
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
        [AvidImport("ue", "actor_get_loc_x")] public static extern double ActorGetLocX(long handle);
        [AvidImport("ue", "actor_get_loc_y")] public static extern double ActorGetLocY(long handle);
        [AvidImport("ue", "actor_get_loc_z")] public static extern double ActorGetLocZ(long handle);
        [AvidImport("ue", "actor_set_loc_xyz")] public static extern int ActorSetLocXYZ(long handle, double x, double y, double z);
        [AvidImport("ue", "actor_add_offset_xyz")] public static extern int ActorAddOffsetXYZ(long handle, double dx, double dy, double dz);
        [AvidImport("ue", "actor_get_rotation")] public static extern int ActorGetRotation(long handle, int outOffset);
        [AvidImport("ue", "actor_set_rotation")] public static extern int ActorSetRotation(long handle, int inOffset);
        [AvidImport("ue", "actor_get_transform")] public static extern int ActorGetTransform(long handle, int outOffset);
        [AvidImport("ue", "actor_set_transform")] public static extern int ActorSetTransform(long handle, int inOffset);
        [AvidImport("ue", "actor_add_world_offset")] public static extern int ActorAddWorldOffset(long handle, double dx, double dy, double dz, int bSweep);
        [AvidImport("ue", "actor_get_world")] public static extern long ActorGetWorld(long handle);
        [AvidImport("ue", "actor_destroy")] public static extern int ActorDestroy(long handle);
        [AvidImport("ue", "actor_get_component")] public static extern long ActorGetComponent(long handle, int classOff, int classLen);
        [AvidImport("ue", "actor_add_component")] public static extern long ActorAddComponent(long handle, int classOff, int classLen, int bSetAsRoot);
        [AvidImport("ue", "world_spawn_actor")] public static extern long WorldSpawnActor(long worldHandle, int classOff, int classLen, int transformOff);
        [AvidImport("ue", "world_line_trace_single")] public static extern int WorldLineTraceSingle(long worldHandle, int inOff, int outOff, int channel, long ignoreActorHandle);
        [AvidImport("ue", "world_overlap_sphere_actors")] public static extern int WorldOverlapSphereActors(long worldHandle, int centerOff, double radius, int channel, long ignoreActorHandle, int outHandlesOff, int maxCount);
        [AvidImport("ue", "event_bind_multicast")] public static extern int EventBindMulticast(long targetHandle, int propOff, int propLen, int eventId);
        [AvidImport("ue", "event_unbind")] public static extern int EventUnbind(int eventId);
        [AvidImport("ue", "world_net_mode")] public static extern int WorldNetMode(long worldHandle);
        [AvidImport("ue", "world_get_time_seconds")] public static extern double WorldGetTimeSeconds(long worldHandle);
        [AvidImport("ue", "actor_has_authority")] public static extern int ActorHasAuthority(long actorHandle);
        [AvidImport("ue", "actor_set_replicates")] public static extern int ActorSetReplicates(long actorHandle, int bReplicates, int bReplicateMovement);
        [AvidImport("ue", "actor_attach_static_mesh")] public static extern long ActorAttachStaticMesh(long actorHandle, int meshOff, int meshLen, int matOff, int matLen, int paramsOff);
        [AvidImport("ue", "actor_set_mesh_color")] public static extern int ActorSetMeshColor(long actorHandle, float r, float g, float b, float emissive);
        [AvidImport("ue", "world_draw_debug_line")] public static extern void WorldDrawDebugLine(long worldHandle, int inOff, float duration, float thickness);
        [AvidImport("ue", "world_draw_debug_sphere")] public static extern void WorldDrawDebugSphere(long worldHandle, int inOff, float radius, float duration, float thickness);
        [AvidImport("ue", "world_draw_debug_cylinder")] public static extern void WorldDrawDebugCylinder(long worldHandle, int inOff, float radius, float duration, float thickness);
        [AvidImport("ue", "world_find_actor_by_class")] public static extern long WorldFindActorByClass(long worldHandle, int classOff, int classLen);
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
        internal bool __AvidIsDestroyed;

        public AvidObject() { }
        public AvidObject(long handle) { NativeHandle = handle; }

        public bool IsValidHandle => NativeHandle != 0L;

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

    /// <summary>
    /// UE 5.8 Gameplay World &amp; Physics helpers (SpawnActor, LineTraceSingleByChannel, OverlapSphereActors).
    /// </summary>
    public static class UeWorld
    {
        public const int ECC_WorldStatic = 0;
        public const int ECC_WorldDynamic = 1;
        public const int ECC_Pawn = 2;
        public const int ECC_Visibility = 3;
        public const int ECC_Camera = 4;
        public const int ECC_PhysicsBody = 5;

        public static long SpawnActor(long worldHandle, string className, FVector location, FRotator rotation)
        {
            int classLen = UeScratch.WriteStringUtf16(0, className);
            UeScratch.WriteVector(512, location);
            UeScratch.WriteRotator(536, rotation);
            return UeHost.WorldSpawnActor(worldHandle, 0, classLen, 512);
        }

        public static bool LineTraceSingle(
            long worldHandle,
            FVector start,
            FVector end,
            out FHitResult hit,
            int channel = ECC_Visibility,
            long ignoreActorHandle = 0L)
        {
            UeScratch.WriteVector(0, start);
            UeScratch.WriteVector(24, end);
            int didHit = UeHost.WorldLineTraceSingle(worldHandle, 0, 1024, channel, ignoreActorHandle);
            if (didHit != 0)
            {
                hit = UeReflect.ReadHitResult(1024);
                return true;
            }
            hit = default;
            return false;
        }

        public static System.Collections.Generic.List<long> OverlapSphereActors(
            long worldHandle,
            FVector center,
            double radius,
            int channel = ECC_WorldDynamic,
            long ignoreActorHandle = 0L,
            int maxCount = 64)
        {
            UeScratch.WriteVector(0, center);
            int cap = maxCount > 128 ? 128 : (maxCount < 1 ? 1 : maxCount);
            int count = UeHost.WorldOverlapSphereActors(worldHandle, 0, radius, channel, ignoreActorHandle, 1024, cap);
            var list = new System.Collections.Generic.List<long>(count > 0 ? count : 1);
            for (int i = 0; i < count; i++)
            {
                list.Add(UeScratch.ReadI64(1024 + (i << 3)));
            }
            return list;
        }

        public static long FindActorByClass(long worldHandle, string className)
        {
            int len = UeScratch.WriteStringUtf16(0, className);
            return UeHost.WorldFindActorByClass(worldHandle, 0, len);
        }

        public static double GetTimeSeconds(long worldHandle) => UeHost.WorldGetTimeSeconds(worldHandle);
    }

    /// <summary>
    /// Multiplayer authority and replication helpers matching Unreal Engine's ENetMode and AActor authority model.
    /// </summary>
    public static class UeNet
    {
        public const int NM_Standalone = 0;
        public const int NM_DedicatedServer = 1;
        public const int NM_ListenServer = 2;
        public const int NM_Client = 3;

        public static int GetNetMode(long worldHandle) => UeHost.WorldNetMode(worldHandle);
        public static bool IsServer(long worldHandle) => UeHost.WorldNetMode(worldHandle) != NM_Client;
        public static bool HasAuthority(long actorHandle) => UeHost.ActorHasAuthority(actorHandle) != 0;
        public static void SetReplicates(long actorHandle, bool replicates, bool replicateMovement = true)
            => UeHost.ActorSetReplicates(actorHandle, replicates ? 1 : 0, replicateMovement ? 1 : 0);
    }

    /// <summary>
    /// Zero-dependency 3D visual/debug rendering primitives (tracers, orbital beams, explosion shockwaves, range rings).
    /// </summary>
    public static class UeDebug
    {
        public static void DrawLine(long worldHandle, FVector start, FVector end, FLinearColor color, float duration = 0.05f, float thickness = 2.0f)
        {
            UeScratch.WriteVector(0, start);
            UeScratch.WriteVector(24, end);
            UeScratch.WriteF32(48, color.R);
            UeScratch.WriteF32(52, color.G);
            UeScratch.WriteF32(56, color.B);
            UeScratch.WriteF32(60, color.A);
            UeHost.WorldDrawDebugLine(worldHandle, 0, duration, thickness);
        }

        public static void DrawSphere(long worldHandle, FVector center, float radius, FLinearColor color, float duration = 0.1f, float thickness = 2.0f)
        {
            UeScratch.WriteVector(0, center);
            UeScratch.WriteF32(24, color.R);
            UeScratch.WriteF32(28, color.G);
            UeScratch.WriteF32(32, color.B);
            UeScratch.WriteF32(36, color.A);
            UeHost.WorldDrawDebugSphere(worldHandle, 0, radius, duration, thickness);
        }

        public static void DrawCylinder(long worldHandle, FVector start, FVector end, float radius, FLinearColor color, float duration = 0.1f, float thickness = 3.0f)
        {
            UeScratch.WriteVector(0, start);
            UeScratch.WriteVector(24, end);
            UeScratch.WriteF32(48, color.R);
            UeScratch.WriteF32(52, color.G);
            UeScratch.WriteF32(56, color.B);
            UeScratch.WriteF32(60, color.A);
            UeHost.WorldDrawDebugCylinder(worldHandle, 0, radius, duration, thickness);
        }
    }

    /// <summary>
    /// Generic UE Dynamic Multicast Delegate event dispatcher for C# callbacks (OnDestroyed, Overlap, UI OnClicked, Blueprint Dispatchers).
    /// </summary>
    public static class UeEvents
    {
        private static int _nextEventId = 1;
        private static int[] _ids;
        private static System.Action<long, long>[] _cbs;
        private static int _count;

        public static int BindMulticast(long targetHandle, string delegatePropertyName, System.Action<long, long> callback)
        {
            if (targetHandle == 0L || callback == null) return 0;
            int id = _nextEventId++;
            int len = UeScratch.WriteStringUtf16(0, delegatePropertyName);
            int ok = UeHost.EventBindMulticast(targetHandle, 0, len, id);
            if (ok == 0) return 0;
            if (_ids == null)
            {
                _ids = new int[8];
                _cbs = new System.Action<long, long>[8];
            }
            else if (_count == _ids.Length)
            {
                int nextCap = _ids.Length * 2;
                int[] nextIds = new int[nextCap];
                var nextCbs = new System.Action<long, long>[nextCap];
                for (int i = 0; i < _count; i++) { nextIds[i] = _ids[i]; nextCbs[i] = _cbs[i]; }
                _ids = nextIds;
                _cbs = nextCbs;
            }
            _ids[_count] = id;
            _cbs[_count] = callback;
            _count = _count + 1;
            return id;
        }

        public static void Unbind(int eventId)
        {
            if (eventId <= 0) return;
            UeHost.EventUnbind(eventId);
            for (int i = 0; i < _count; i++)
            {
                if (_ids[i] == eventId)
                {
                    _ids[i] = _ids[_count - 1];
                    _cbs[i] = _cbs[_count - 1];
                    _cbs[_count - 1] = null;
                    _count = _count - 1;
                    return;
                }
            }
        }

        [AvidExport("__avid_dispatch_event")]
        public static int __DispatchEvent(int eventId, long targetHandle, long payloadHandle)
        {
            for (int i = 0; i < _count; i++)
            {
                if (_ids[i] == eventId)
                {
                    var cb = _cbs[i];
                    if (cb != null) cb(targetHandle, payloadHandle);
                    return 1;
                }
            }
            return 0;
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
            __AvidIsDestroyed = true;
            if (_destroyCts != null) _destroyCts.Cancel();
        }

        public virtual void BeginPlay() { }
        public virtual void Tick(float deltaSeconds) { }
        public virtual void EndPlay() { }

        public long GetWorldHandle() => UeHost.ActorGetWorld(NativeHandle);
        public bool HasAuthority() => UeHost.ActorHasAuthority(NativeHandle) != 0;
        public void SetReplicates(bool replicates, bool replicateMovement = true) => UeNet.SetReplicates(NativeHandle, replicates, replicateMovement);

        public long AttachStaticMesh(
            string meshAssetPath,
            string materialAssetPath,
            FVector scale,
            FVector relativeOffset,
            bool enableCollision = true,
            bool setAsRoot = true)
        {
            int meshLen = UeScratch.WriteStringUtf16(0, meshAssetPath);
            int matLen = UeScratch.WriteStringUtf16(512, materialAssetPath);
            UeScratch.WriteVector(1024, scale);
            UeScratch.WriteVector(1048, relativeOffset);
            int flags = (enableCollision ? 1 : 0) | (setAsRoot ? 2 : 0);
            UeScratch.WriteI32(1072, flags);
            return UeHost.ActorAttachStaticMesh(NativeHandle, 0, meshLen, 512, matLen, 1024);
        }

        public bool SetMeshColor(FLinearColor color, float emissive = 1.0f)
            => UeHost.ActorSetMeshColor(NativeHandle, color.R, color.G, color.B, emissive) != 0;

        public bool DestroyActor()
        {
            __AvidIsDestroyed = true;
            return UeHost.ActorDestroy(NativeHandle) != 0;
        }
        public bool AddActorWorldOffset(FVector delta, bool sweep = false) => UeHost.ActorAddWorldOffset(NativeHandle, delta.X, delta.Y, delta.Z, sweep ? 1 : 0) != 0;

        public FTransform GetActorTransform()
        {
            UeHost.ActorGetTransform(NativeHandle, UeScratch.HostOffset);
            return UeScratch.ReadTransform(UeScratch.HostOffset);
        }

        public bool SetActorTransform(FTransform transform)
        {
            UeScratch.WriteTransform(UeScratch.HostOffset, transform);
            return UeHost.ActorSetTransform(NativeHandle, UeScratch.HostOffset) != 0;
        }

        public long GetComponentByClass(string componentClassName)
        {
            int len = UeScratch.WriteStringUtf16(0, componentClassName);
            return UeHost.ActorGetComponent(NativeHandle, 0, len);
        }

        public long AddComponentByClass(string componentClassName, bool setAsRoot = false)
        {
            int len = UeScratch.WriteStringUtf16(0, componentClassName);
            return UeHost.ActorAddComponent(NativeHandle, 0, len, setAsRoot ? 1 : 0);
        }

        public int BindEvent(string delegatePropertyName, System.Action<long, long> callback)
        {
            return UeEvents.BindMulticast(NativeHandle, delegatePropertyName, callback);
        }

        public FVector GetActorLocation()
        {
            UeHost.ActorGetLocation(NativeHandle, UeScratch.HostOffset);
            return UeScratch.ReadVector(UeScratch.HostOffset);
        }

        public bool SetActorLocation(FVector location)
        {
            return UeHost.ActorSetLocXYZ(NativeHandle, location.X, location.Y, location.Z) != 0;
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

        public static int GetInt(long objHandle, int propToken)
            => UeHost.ReflectGetProp(objHandle, propToken, OutOffset, 8) >= 4 ? UeScratch.ReadI32(OutOffset) : 0;

        public static bool SetInt(long objHandle, int propToken, int value)
        {
            UeScratch.WriteI32(ArgsOffset, value);
            return UeHost.ReflectSetProp(objHandle, propToken, ArgsOffset, 4) != 0;
        }

        public static float GetFloat(long objHandle, int propToken)
            => UeHost.ReflectGetProp(objHandle, propToken, OutOffset, 8) >= 4 ? UeScratch.ReadF32(OutOffset) : 0.0f;

        public static bool SetFloat(long objHandle, int propToken, float value)
        {
            UeScratch.WriteF32(ArgsOffset, value);
            return UeHost.ReflectSetProp(objHandle, propToken, ArgsOffset, 4) != 0;
        }

        public static bool GetBool(long objHandle, int propToken)
            => UeHost.ReflectGetProp(objHandle, propToken, OutOffset, 8) >= 4 && UeScratch.ReadI32(OutOffset) != 0;

        public static bool SetBool(long objHandle, int propToken, bool value)
        {
            UeScratch.WriteI32(ArgsOffset, value ? 1 : 0);
            return UeHost.ReflectSetProp(objHandle, propToken, ArgsOffset, 4) != 0;
        }

        public static string GetString(long objHandle, int propToken)
        {
            int bytes = UeHost.ReflectGetProp(objHandle, propToken, OutOffset, MaxOutBytes);
            if (bytes < 4) return "";
            int nextOff;
            return ReadLenPrefixedString(OutOffset, out nextOff);
        }

        public static bool SetString(long objHandle, int propToken, string value)
        {
            int bytes = WriteLenPrefixedString(ArgsOffset, value ?? "");
            return UeHost.ReflectSetProp(objHandle, propToken, ArgsOffset, bytes) != 0;
        }

        public static long GetObject(long objHandle, int propToken)
            => UeHost.ReflectGetProp(objHandle, propToken, OutOffset, 16) >= 8 ? UeScratch.ReadI64(OutOffset) : 0L;

        public static FVector GetVector(long objHandle, int propToken)
            => UeHost.ReflectGetProp(objHandle, propToken, OutOffset, 32) >= 24 ? UeScratch.ReadVector(OutOffset) : FVector.Zero;

        public static bool SetVector(long objHandle, int propToken, FVector value)
        {
            UeScratch.WriteVector(ArgsOffset, value);
            return UeHost.ReflectSetProp(objHandle, propToken, ArgsOffset, 24) != 0;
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
