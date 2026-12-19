// AvidScript 2.2 Native Android ARM64 Zero-JIT AOT (.cwasm) Verification Runner
// Links directly against Wasmtime v45 C-API (libwasmtime.a) for aarch64-linux-android.
// Executes a real AvidScript 2.1 C# 12 WasmGC + Exceptions + Async + Host FFI + 100k LCG
// precompiled .cwasm module on physical ARM64 silicon with ZERO JIT compilation at runtime.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

#include <wasmtime.h>

namespace
{

double NowMs()
{
	struct timespec ts {};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) * 1e-6;
}

double MedianOf(std::vector<double> vals)
{
	if (vals.empty())
	{
		return 0.0;
	}
	std::sort(vals.begin(), vals.end());
	return vals[vals.size() / 2];
}

int32_t NativeLcgCompute(int32_t iterations, int32_t seed)
{
	uint32_t acc = static_cast<uint32_t>(seed);
	for (int32_t i = 0; i < iterations; ++i)
	{
		acc = (acc * 1664525u + 1013904223u) ^ static_cast<uint32_t>(i);
	}
	return static_cast<int32_t>(acc);
}

int32_t NativeGcStressChecksum(int32_t count)
{
	int32_t checksum = 0;
	for (int32_t i = 0; i < count; ++i)
	{
		int32_t rating = (i & 255) * 2 + ((i * 3) & 63);
		checksum = (checksum * 31) ^ rating;
	}
	return checksum;
}

std::string ConsumeWasmtimeError(wasmtime_error_t* err)
{
	if (!err)
	{
		return {};
	}
	wasm_name_t msg {};
	wasmtime_error_message(err, &msg);
	std::string out(msg.data, msg.size);
	wasm_byte_vec_delete(&msg);
	wasmtime_error_delete(err);
	return out;
}

std::string ConsumeWasmTrap(wasm_trap_t* trap)
{
	if (!trap)
	{
		return {};
	}
	wasm_message_t msg {};
	wasm_trap_message(trap, &msg);
	std::string out(msg.data, msg.size);
	wasm_byte_vec_delete(&msg);
	wasm_trap_delete(trap);
	return out;
}

bool ReadWholeFile(const char* path, std::vector<uint8_t>& outBytes, std::string& outErr)
{
	FILE* f = std::fopen(path, "rb");
	if (!f)
	{
		outErr = std::string("Failed to open file: ") + path;
		return false;
	}
	if (std::fseek(f, 0, SEEK_END) != 0)
	{
		std::fclose(f);
		outErr = "fseek failed";
		return false;
	}
	long size = std::ftell(f);
	if (size <= 0)
	{
		std::fclose(f);
		outErr = "File is empty or unreadable";
		return false;
	}
	std::fseek(f, 0, SEEK_SET);
	outBytes.resize(static_cast<size_t>(size));
	size_t nread = std::fread(outBytes.data(), 1, static_cast<size_t>(size), f);
	std::fclose(f);
	if (nread != static_cast<size_t>(size))
	{
		outErr = "Short read";
		return false;
	}
	return true;
}

bool IsAarch64Elf(const std::vector<uint8_t>& bytes)
{
	if (bytes.size() < 20)
	{
		return false;
	}
	if (bytes[0] != 0x7F || bytes[1] != 'E' || bytes[2] != 'L' || bytes[3] != 'F')
	{
		return false;
	}
	// ELF64, little-endian, e_machine == EM_AARCH64 (183)
	uint16_t machine = static_cast<uint16_t>(bytes[18]) | (static_cast<uint16_t>(bytes[19]) << 8);
	return bytes[4] == 2 && bytes[5] == 1 && machine == 183;
}

std::string JsonEscape(const std::string& s)
{
	std::string out;
	out.reserve(s.size() + 8);
	for (unsigned char c : s)
	{
		switch (c)
		{
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20)
			{
				char buf[8];
				std::snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			}
			else
			{
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}

// ---------------------------------------------------------------------------
// Mock UE Host FFI state (mirrors AvidScriptRuntimeHost / MockUeRunner ABI)
// ---------------------------------------------------------------------------
struct HostActorState
{
	int64_t handle = 0;
	std::string name;
	double locX = 0.0;
	double locY = 0.0;
	double locZ = 0.0;
	double pitch = 0.0;
	double yaw = 0.0;
	double roll = 0.0;
	std::unordered_map<int32_t, int32_t> propsI32;
	std::unordered_map<int32_t, int64_t> propsI64;
	std::unordered_map<int32_t, float> propsF32;
	std::unordered_map<int32_t, double> propsF64;
	std::unordered_map<int32_t, std::string> propsStr;
};

struct HostState
{
	std::unordered_map<int64_t, HostActorState> actors;
	std::vector<std::string> logs;
	int64_t ffiCallCount = 0;

	HostActorState& GetActor(int64_t handle)
	{
		auto it = actors.find(handle);
		if (it == actors.end())
		{
			HostActorState a;
			a.handle = handle;
			a.name = "AndroidActor_" + std::to_string(handle);
			it = actors.emplace(handle, std::move(a)).first;
		}
		return it->second;
	}
};

struct HostEnv
{
	HostState* state = nullptr;
	int opcode = 0;
};

bool GetCallerMemory(wasmtime_caller_t* caller, uint8_t*& outData, size_t& outSize)
{
	wasmtime_extern_t ext {};
	if (!wasmtime_caller_export_get(caller, "memory", 6, &ext))
	{
		return false;
	}
	if (ext.kind != WASMTIME_EXTERN_MEMORY)
	{
		wasmtime_extern_delete(&ext);
		return false;
	}
	wasmtime_context_t* ctx = wasmtime_caller_context(caller);
	outData = wasmtime_memory_data(ctx, &ext.of.memory);
	outSize = wasmtime_memory_data_size(ctx, &ext.of.memory);
	return outData != nullptr;
}

std::string ReadUtf16AsciiFromScratch(const uint8_t* mem, size_t memSize, int32_t off, int32_t chars)
{
	if (off < 0 || chars <= 0)
	{
		return {};
	}
	const size_t byteLen = static_cast<size_t>(chars) * 2;
	if (static_cast<size_t>(off) + byteLen > memSize)
	{
		return {};
	}
	std::string out;
	out.reserve(static_cast<size_t>(chars));
	for (int32_t i = 0; i < chars; ++i)
	{
		uint16_t ch = 0;
		std::memcpy(&ch, mem + off + i * 2, sizeof(uint16_t));
		out.push_back(ch < 128 ? static_cast<char>(ch) : '?');
	}
	return out;
}

int32_t WriteAsciiAsUtf16ToScratch(uint8_t* mem, size_t memSize, int32_t off, int32_t maxChars, const std::string& s)
{
	if (off < 0 || maxChars <= 0)
	{
		return 0;
	}
	const int32_t n = std::min<int32_t>(static_cast<int32_t>(s.size()), maxChars);
	const size_t byteLen = static_cast<size_t>(n) * 2;
	if (static_cast<size_t>(off) + byteLen > memSize)
	{
		return 0;
	}
	for (int32_t i = 0; i < n; ++i)
	{
		uint16_t ch = static_cast<unsigned char>(s[static_cast<size_t>(i)]);
		std::memcpy(mem + off + i * 2, &ch, sizeof(uint16_t));
	}
	return n;
}

wasm_trap_t* HostDispatchTrampoline(
	void* rawEnv,
	wasmtime_caller_t* caller,
	wasmtime_val_raw_t* vals,
	size_t /*numVals*/)
{
	auto* env = static_cast<HostEnv*>(rawEnv);
	HostState* state = env->state;
	state->ffiCallCount++;

	uint8_t* mem = nullptr;
	size_t memSize = 0;

	switch (env->opcode)
	{
	case 1: // prop_get_i32(h, idx) -> i32
	{
		auto& a = state->GetActor(vals[0].i64);
		auto it = a.propsI32.find(vals[1].i32);
		vals[0].i32 = (it != a.propsI32.end()) ? it->second : 0;
		break;
	}
	case 2: // prop_set_i32(h, idx, v)
		state->GetActor(vals[0].i64).propsI32[vals[1].i32] = vals[2].i32;
		break;
	case 3: // prop_get_i64
	{
		auto& a = state->GetActor(vals[0].i64);
		auto it = a.propsI64.find(vals[1].i32);
		vals[0].i64 = (it != a.propsI64.end()) ? it->second : 0;
		break;
	}
	case 4: // prop_set_i64
		state->GetActor(vals[0].i64).propsI64[vals[1].i32] = vals[2].i64;
		break;
	case 5: // prop_get_f32
	{
		auto& a = state->GetActor(vals[0].i64);
		auto it = a.propsF32.find(vals[1].i32);
		vals[0].f32 = (it != a.propsF32.end()) ? it->second : 0.0f;
		break;
	}
	case 6: // prop_set_f32
		state->GetActor(vals[0].i64).propsF32[vals[1].i32] = vals[2].f32;
		break;
	case 7: // prop_get_f64
	{
		auto& a = state->GetActor(vals[0].i64);
		auto it = a.propsF64.find(vals[1].i32);
		vals[0].f64 = (it != a.propsF64.end()) ? it->second : 0.0;
		break;
	}
	case 8: // prop_set_f64
		state->GetActor(vals[0].i64).propsF64[vals[1].i32] = vals[2].f64;
		break;
	case 9: // prop_get_bool
	{
		auto& a = state->GetActor(vals[0].i64);
		auto it = a.propsI32.find(vals[1].i32);
		vals[0].i32 = (it != a.propsI32.end() && it->second != 0) ? 1 : 0;
		break;
	}
	case 10: // prop_set_bool
		state->GetActor(vals[0].i64).propsI32[vals[1].i32] = (vals[2].i32 != 0) ? 1 : 0;
		break;
	case 11: // prop_get_str(h, idx, outOff, maxChars) -> len
		if (GetCallerMemory(caller, mem, memSize))
		{
			auto& a = state->GetActor(vals[0].i64);
			auto it = a.propsStr.find(vals[1].i32);
			const std::string& s = (it != a.propsStr.end()) ? it->second : std::string();
			vals[0].i32 = WriteAsciiAsUtf16ToScratch(mem, memSize, vals[2].i32, vals[3].i32, s);
		}
		else
		{
			vals[0].i32 = 0;
		}
		break;
	case 12: // prop_set_str(h, idx, inOff, charCount)
		if (GetCallerMemory(caller, mem, memSize))
		{
			std::string s = ReadUtf16AsciiFromScratch(mem, memSize, vals[2].i32, vals[3].i32);
			state->GetActor(vals[0].i64).propsStr[vals[1].i32] = std::move(s);
		}
		break;
	case 13: // actor_get_location(h, outOff) -> 1
		if (GetCallerMemory(caller, mem, memSize))
		{
			auto& a = state->GetActor(vals[0].i64);
			int32_t off = vals[1].i32;
			if (off >= 0 && static_cast<size_t>(off) + 24 <= memSize)
			{
				double vec[3] = { a.locX, a.locY, a.locZ };
				std::memcpy(mem + off, vec, sizeof(vec));
			}
		}
		vals[0].i32 = 1;
		break;
	case 14: // actor_set_location(h, inOff) -> 1
		if (GetCallerMemory(caller, mem, memSize))
		{
			auto& a = state->GetActor(vals[0].i64);
			int32_t off = vals[1].i32;
			if (off >= 0 && static_cast<size_t>(off) + 24 <= memSize)
			{
				double vec[3] {};
				std::memcpy(vec, mem + off, sizeof(vec));
				a.locX = vec[0];
				a.locY = vec[1];
				a.locZ = vec[2];
			}
		}
		vals[0].i32 = 1;
		break;
	case 15: // actor_get_rotation
		if (GetCallerMemory(caller, mem, memSize))
		{
			auto& a = state->GetActor(vals[0].i64);
			int32_t off = vals[1].i32;
			if (off >= 0 && static_cast<size_t>(off) + 24 <= memSize)
			{
				double rot[3] = { a.pitch, a.yaw, a.roll };
				std::memcpy(mem + off, rot, sizeof(rot));
			}
		}
		vals[0].i32 = 1;
		break;
	case 16: // actor_set_rotation
		if (GetCallerMemory(caller, mem, memSize))
		{
			auto& a = state->GetActor(vals[0].i64);
			int32_t off = vals[1].i32;
			if (off >= 0 && static_cast<size_t>(off) + 24 <= memSize)
			{
				double rot[3] {};
				std::memcpy(rot, mem + off, sizeof(rot));
				a.pitch = rot[0];
				a.yaw = rot[1];
				a.roll = rot[2];
			}
		}
		vals[0].i32 = 1;
		break;
	case 17: // object_get_name
		if (GetCallerMemory(caller, mem, memSize))
		{
			auto& a = state->GetActor(vals[0].i64);
			vals[0].i32 = WriteAsciiAsUtf16ToScratch(mem, memSize, vals[1].i32, vals[2].i32, a.name);
		}
		else
		{
			vals[0].i32 = 0;
		}
		break;
	case 18: // log_info(inOff, charCount)
		if (GetCallerMemory(caller, mem, memSize))
		{
			state->logs.push_back(ReadUtf16AsciiFromScratch(mem, memSize, vals[0].i32, vals[1].i32));
		}
		break;
	case 19: // actor_get_loc_x
		vals[0].f64 = state->GetActor(vals[0].i64).locX;
		break;
	case 20: // actor_get_loc_y
		vals[0].f64 = state->GetActor(vals[0].i64).locY;
		break;
	case 21: // actor_get_loc_z
		vals[0].f64 = state->GetActor(vals[0].i64).locZ;
		break;
	case 22: // actor_set_loc_xyz
	{
		auto& a = state->GetActor(vals[0].i64);
		a.locX = vals[1].f64;
		a.locY = vals[2].f64;
		a.locZ = vals[3].f64;
		vals[0].i32 = 1;
		break;
	}
	case 23: // actor_add_offset_xyz
	{
		auto& a = state->GetActor(vals[0].i64);
		a.locX += vals[1].f64;
		a.locY += vals[2].f64;
		a.locZ += vals[3].f64;
		vals[0].i32 = 1;
		break;
	}
	case 24: // actor_has_authority
		vals[0].i32 = 1;
		break;
	case 25: // world_net_mode
		vals[0].i32 = 0;
		break;
	case 26: // world_get_time_seconds
		vals[0].f64 = 1.0;
		break;
	case 27: // generic i32 -> 1
		vals[0].i32 = 1;
		break;
	case 28: // generic i64 -> 0
		vals[0].i64 = 0;
		break;
	case 29: // void debug
	default:
		break;
	}
	return nullptr;
}

void FinalizeHostEnv(void* rawEnv)
{
	delete static_cast<HostEnv*>(rawEnv);
}

wasm_valtype_t* MakeValType(uint8_t kind)
{
	switch (kind)
	{
	case WASM_I32: return wasm_valtype_new_i32();
	case WASM_I64: return wasm_valtype_new_i64();
	case WASM_F32: return wasm_valtype_new_f32();
	case WASM_F64: return wasm_valtype_new_f64();
	default: return wasm_valtype_new_i32();
	}
}

bool DefineHostImport(
	wasmtime_linker_t* linker,
	HostState* state,
	const char* mod,
	const char* name,
	std::initializer_list<uint8_t> params,
	std::initializer_list<uint8_t> results,
	int opcode,
	std::string& outErr)
{
	wasm_valtype_vec_t pVec {};
	wasm_valtype_vec_new_uninitialized(&pVec, params.size());
	size_t idx = 0;
	for (uint8_t k : params)
	{
		pVec.data[idx++] = MakeValType(k);
	}

	wasm_valtype_vec_t rVec {};
	wasm_valtype_vec_new_uninitialized(&rVec, results.size());
	idx = 0;
	for (uint8_t k : results)
	{
		rVec.data[idx++] = MakeValType(k);
	}

	wasm_functype_t* ft = wasm_functype_new(&pVec, &rVec);
	auto* env = new HostEnv { state, opcode };
	wasmtime_error_t* err = wasmtime_linker_define_func_unchecked(
		linker,
		mod, std::strlen(mod),
		name, std::strlen(name),
		ft,
		&HostDispatchTrampoline,
		env,
		&FinalizeHostEnv);
	wasm_functype_delete(ft);
	if (err)
	{
		outErr = ConsumeWasmtimeError(err);
		return false;
	}
	return true;
}

bool BindStandardUeImports(wasmtime_linker_t* linker, HostState* state, std::string& outErr)
{
	struct Binding
	{
		const char* name;
		std::initializer_list<uint8_t> params;
		std::initializer_list<uint8_t> results;
		int opcode;
	};
	const Binding bindings[] = {
		{ "prop_get_i32", { WASM_I64, WASM_I32 }, { WASM_I32 }, 1 },
		{ "prop_set_i32", { WASM_I64, WASM_I32, WASM_I32 }, {}, 2 },
		{ "prop_get_i64", { WASM_I64, WASM_I32 }, { WASM_I64 }, 3 },
		{ "prop_set_i64", { WASM_I64, WASM_I32, WASM_I64 }, {}, 4 },
		{ "prop_get_f32", { WASM_I64, WASM_I32 }, { WASM_F32 }, 5 },
		{ "prop_set_f32", { WASM_I64, WASM_I32, WASM_F32 }, {}, 6 },
		{ "prop_get_f64", { WASM_I64, WASM_I32 }, { WASM_F64 }, 7 },
		{ "prop_set_f64", { WASM_I64, WASM_I32, WASM_F64 }, {}, 8 },
		{ "prop_get_bool", { WASM_I64, WASM_I32 }, { WASM_I32 }, 9 },
		{ "prop_set_bool", { WASM_I64, WASM_I32, WASM_I32 }, {}, 10 },
		{ "prop_get_str", { WASM_I64, WASM_I32, WASM_I32, WASM_I32 }, { WASM_I32 }, 11 },
		{ "prop_set_str", { WASM_I64, WASM_I32, WASM_I32, WASM_I32 }, {}, 12 },
		{ "actor_get_location", { WASM_I64, WASM_I32 }, { WASM_I32 }, 13 },
		{ "actor_set_location", { WASM_I64, WASM_I32 }, { WASM_I32 }, 14 },
		{ "actor_get_rotation", { WASM_I64, WASM_I32 }, { WASM_I32 }, 15 },
		{ "actor_set_rotation", { WASM_I64, WASM_I32 }, { WASM_I32 }, 16 },
		{ "object_get_name", { WASM_I64, WASM_I32, WASM_I32 }, { WASM_I32 }, 17 },
		{ "log_info", { WASM_I32, WASM_I32 }, {}, 18 },
		{ "actor_get_loc_x", { WASM_I64 }, { WASM_F64 }, 19 },
		{ "actor_get_loc_y", { WASM_I64 }, { WASM_F64 }, 20 },
		{ "actor_get_loc_z", { WASM_I64 }, { WASM_F64 }, 21 },
		{ "actor_set_loc_xyz", { WASM_I64, WASM_F64, WASM_F64, WASM_F64 }, { WASM_I32 }, 22 },
		{ "actor_add_offset_xyz", { WASM_I64, WASM_F64, WASM_F64, WASM_F64 }, { WASM_I32 }, 23 },
		{ "actor_has_authority", { WASM_I64 }, { WASM_I32 }, 24 },
		{ "world_net_mode", { WASM_I64 }, { WASM_I32 }, 25 },
		{ "world_get_time_seconds", { WASM_I64 }, { WASM_F64 }, 26 },
		{ "actor_set_replicates", { WASM_I64, WASM_I32, WASM_I32 }, { WASM_I32 }, 27 },
		{ "actor_set_mesh_color", { WASM_I64, WASM_F32, WASM_F32, WASM_F32, WASM_F32 }, { WASM_I32 }, 27 },
		{ "actor_attach_static_mesh", { WASM_I64, WASM_I32, WASM_I32, WASM_I32, WASM_I32, WASM_I32 }, { WASM_I64 }, 28 },
		{ "world_find_actor_by_class", { WASM_I64, WASM_I32, WASM_I32 }, { WASM_I64 }, 28 },
		{ "world_draw_debug_line", { WASM_I64, WASM_I32, WASM_F32, WASM_F32 }, {}, 29 },
		{ "world_draw_debug_sphere", { WASM_I64, WASM_I32, WASM_F32, WASM_F32, WASM_F32 }, {}, 29 },
		{ "world_draw_debug_cylinder", { WASM_I64, WASM_I32, WASM_F32, WASM_F32, WASM_F32 }, {}, 29 },
	};
	for (const auto& b : bindings)
	{
		if (!DefineHostImport(linker, state, "ue", b.name, b.params, b.results, b.opcode, outErr))
		{
			return false;
		}
	}
	return true;
}

bool GetExportFunc(
	wasmtime_context_t* ctx,
	wasmtime_instance_t* inst,
	const char* name,
	wasmtime_func_t& outFunc,
	std::string& outErr)
{
	wasmtime_extern_t ext {};
	if (!wasmtime_instance_export_get(ctx, inst, name, std::strlen(name), &ext))
	{
		outErr = std::string("Missing WASM export: ") + name;
		return false;
	}
	if (ext.kind != WASMTIME_EXTERN_FUNC)
	{
		wasmtime_extern_delete(&ext);
		outErr = std::string("WASM export is not a function: ") + name;
		return false;
	}
	outFunc = ext.of.func;
	return true;
}

bool CallUnchecked(
	wasmtime_context_t* ctx,
	const wasmtime_func_t& func,
	wasmtime_val_raw_t* slots,
	size_t numSlots,
	std::string& outErr)
{
	wasm_trap_t* trap = nullptr;
	wasmtime_error_t* err = wasmtime_func_call_unchecked(ctx, &func, slots, numSlots, &trap);
	if (err)
	{
		outErr = ConsumeWasmtimeError(err);
		return false;
	}
	if (trap)
	{
		outErr = std::string("WASM trap: ") + ConsumeWasmTrap(trap);
		return false;
	}
	return true;
}

struct TestCheck
{
	std::string name;
	bool passed = false;
	std::string detail;
};

} // namespace

int main(int argc, char** argv)
{
	const char* cwasmPath = nullptr;
	const char* rejectCwasmPath = nullptr;
	bool jsonOutput = false;

	for (int i = 1; i < argc; ++i)
	{
		if (std::strcmp(argv[i], "--cwasm") == 0 && i + 1 < argc)
		{
			cwasmPath = argv[++i];
		}
		else if (std::strcmp(argv[i], "--reject-cwasm") == 0 && i + 1 < argc)
		{
			rejectCwasmPath = argv[++i];
		}
		else if (std::strcmp(argv[i], "--json") == 0)
		{
			jsonOutput = true;
		}
		else if (cwasmPath == nullptr)
		{
			cwasmPath = argv[i];
		}
	}

	if (!cwasmPath)
	{
		std::fprintf(stderr, "Usage: %s --cwasm <android_arm64.cwasm> [--reject-cwasm <win64.cwasm>] [--json]\n", argv[0]);
		return 2;
	}

	std::vector<TestCheck> checks;
	auto Record = [&](const std::string& name, bool ok, const std::string& detail)
	{
		checks.push_back(TestCheck { name, ok, detail });
		if (!jsonOutput)
		{
			std::printf("[%s] %s: %s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.c_str());
		}
	};

	std::vector<uint8_t> cwasmBytes;
	std::string ioErr;
	if (!ReadWholeFile(cwasmPath, cwasmBytes, ioErr))
	{
		std::fprintf(stderr, "FATAL: %s\n", ioErr.c_str());
		return 3;
	}

	// Check 1: Valid ELF64 AArch64 precompiled image
	const bool elfOk = IsAarch64Elf(cwasmBytes);
	Record("cwasm_elf64_aarch64_header", elfOk,
		"size=" + std::to_string(cwasmBytes.size()) + "B");

	// Configure Wasmtime v45 engine matching FAvidScriptAotPrecompiler::ConfigureAotConfig (AndroidArm64)
	wasm_config_t* cfg = wasm_config_new();
	if (!cfg)
	{
		std::fprintf(stderr, "FATAL: wasm_config_new failed\n");
		return 4;
	}

#ifdef WASMTIME_FEATURE_COMPILER
	wasmtime_config_strategy_set(cfg, WASMTIME_STRATEGY_CRANELIFT);
	wasmtime_config_cranelift_opt_level_set(cfg, WASMTIME_OPT_LEVEL_SPEED);
	avidscript_wasmtime_config_compiler_inlining_set(cfg, AVIDSCRIPT_WASMTIME_INLINING_ALL);
#endif
	wasmtime_config_wasm_function_references_set(cfg, true);
	wasmtime_config_wasm_gc_set(cfg, true);
	wasmtime_config_wasm_exceptions_set(cfg, true);
	wasmtime_config_wasm_tail_call_set(cfg, true);
	wasmtime_config_epoch_interruption_set(cfg, true);

	wasm_engine_t* engine = wasm_engine_new_with_config(cfg);
	if (!engine)
	{
		std::fprintf(stderr, "FATAL: wasm_engine_new_with_config failed\n");
		return 5;
	}

	// Check 2: Zero-JIT .cwasm deserialization (no Cranelift compilation!)
	wasmtime_module_t* module = nullptr;
	const double tDeser0 = NowMs();
	wasmtime_error_t* err = wasmtime_module_deserialize(engine, cwasmBytes.data(), cwasmBytes.size(), &module);
	const double deserializeMs = NowMs() - tDeser0;
	if (err != nullptr || module == nullptr)
	{
		std::string msg = ConsumeWasmtimeError(err);
		Record("zero_jit_cwasm_deserialize", false, msg);
		wasm_engine_delete(engine);
		return 6;
	}
	Record("zero_jit_cwasm_deserialize", true,
		"deserialize_ms=" + std::to_string(deserializeMs));

	// Optional Check 3: Cross-arch fail-closed safety (reject Win64 x86-64 .cwasm on ARM64)
	if (rejectCwasmPath != nullptr)
	{
		std::vector<uint8_t> badBytes;
		std::string badIoErr;
		if (ReadWholeFile(rejectCwasmPath, badBytes, badIoErr))
		{
			wasmtime_module_t* badMod = nullptr;
			wasmtime_error_t* badErr = wasmtime_module_deserialize(engine, badBytes.data(), badBytes.size(), &badMod);
			const bool rejected = (badErr != nullptr && badMod == nullptr);
			std::string rejectReason = rejected ? ConsumeWasmtimeError(badErr) : "UNEXPECTEDLY ACCEPTED";
			if (badMod)
			{
				wasmtime_module_delete(badMod);
			}
			Record("cross_arch_fail_closed_reject_win64", rejected, rejectReason);
		}
		else
		{
			Record("cross_arch_fail_closed_reject_win64", false, badIoErr);
		}
	}

	// Check 4: Instantiate with Host FFI bindings & epoch deadline
	HostState hostState;
	constexpr int64_t kActorHandle = 0x0000000100000001LL;
	{
		auto& actor = hostState.GetActor(kActorHandle);
		actor.propsI32[0] = 100;
		actor.propsF32[1] = 75.0f;
		actor.propsStr[2] = "Thor";
		actor.locX = 5.0;
		actor.locY = 10.0;
		actor.locZ = 20.0;
	}

	const double tInst0 = NowMs();
	wasmtime_store_t* store = wasmtime_store_new(engine, nullptr, nullptr);
	wasmtime_context_t* ctx = wasmtime_store_context(store);
	wasmtime_context_set_epoch_deadline(ctx, 1000000);

	wasmtime_linker_t* linker = wasmtime_linker_new(engine);
	std::string bindErr;
	if (!BindStandardUeImports(linker, &hostState, bindErr))
	{
		Record("host_ffi_bind_and_instantiate", false, bindErr);
		wasmtime_linker_delete(linker);
		wasmtime_store_delete(store);
		wasmtime_module_delete(module);
		wasm_engine_delete(engine);
		return 7;
	}

	wasmtime_instance_t instance {};
	wasm_trap_t* instTrap = nullptr;
	err = wasmtime_linker_instantiate(linker, ctx, module, &instance, &instTrap);
	const double instantiateMs = NowMs() - tInst0;
	if (err || instTrap)
	{
		std::string msg = err ? ConsumeWasmtimeError(err) : ConsumeWasmTrap(instTrap);
		Record("host_ffi_bind_and_instantiate", false, msg);
		wasmtime_linker_delete(linker);
		wasmtime_store_delete(store);
		wasmtime_module_delete(module);
		wasm_engine_delete(engine);
		return 8;
	}
	Record("host_ffi_bind_and_instantiate", true,
		"instantiate_ms=" + std::to_string(instantiateMs));

	// Check 5: WasmGC classes + inheritance + List<T> + Dictionary<string,int> + string interpolation
	{
		wasmtime_func_t fn {};
		std::string callErr;
		bool ok = GetExportFunc(ctx, &instance, "verify_wasmgc_collections_and_strings", fn, callErr);
		int32_t res = 0;
		if (ok)
		{
			wasmtime_val_raw_t slots[1] {};
			slots[0].i32 = 8;
			ok = CallUnchecked(ctx, fn, slots, 1, callErr);
			res = slots[0].i32;
		}
		const bool logOk = !hostState.logs.empty() &&
			hostState.logs.back() == "First=Unit_1:23|Count=7|Removed=1|Total=832";
		const bool passed = ok && res == 832 && logOk;
		Record("wasmgc_list_dict_string_interpolation", passed,
			ok ? ("result=" + std::to_string(res) + " expected=832 log=" + (hostState.logs.empty() ? "<none>" : hostState.logs.back()))
			   : callErr);
	}

	// Check 6: Wasm 3.0 Exceptions (nested try/catch/finally + typed discrimination)
	{
		wasmtime_func_t fn {};
		std::string callErr;
		bool ok = GetExportFunc(ctx, &instance, "verify_exceptions_and_finally", fn, callErr);
		int32_t throwRes = 0;
		int32_t noThrowRes = 0;
		if (ok)
		{
			wasmtime_val_raw_t s1[1] {};
			s1[0].i32 = 1;
			ok = CallUnchecked(ctx, fn, s1, 1, callErr);
			throwRes = s1[0].i32;
		}
		if (ok)
		{
			wasmtime_val_raw_t s2[1] {};
			s2[0].i32 = 0;
			ok = CallUnchecked(ctx, fn, s2, 1, callErr);
			noThrowRes = s2[0].i32;
		}
		const bool passed = ok && throwRes == 379 && noThrowRes == 1170;
		Record("wasm_exceptions_try_catch_finally", passed,
			ok ? ("throw_path=" + std::to_string(throwRes) + " (exp 379), normal_path=" + std::to_string(noThrowRes) + " (exp 1170)")
			   : callErr);
	}

	// Check 7: Async Task<int> state machine + Task.DelayTicks + exception across await
	{
		wasmtime_func_t fn {};
		std::string callErr;
		bool ok = GetExportFunc(ctx, &instance, "verify_async_task", fn, callErr);
		int32_t res = 0;
		if (ok)
		{
			wasmtime_val_raw_t slots[1] {};
			slots[0].i32 = 6;
			ok = CallUnchecked(ctx, fn, slots, 1, callErr);
			res = slots[0].i32;
		}
		const bool passed = ok && res == 240;
		Record("async_task_delay_and_exception", passed,
			ok ? ("result=" + std::to_string(res) + " expected=240") : callErr);
	}

	// Check 8: Host FFI imports + UPROPERTY sync + UTF-16 strings + 64-bit LWC double FVector
	{
		wasmtime_func_t fn {};
		std::string callErr;
		bool ok = GetExportFunc(ctx, &instance, "verify_host_ffi_and_lwc", fn, callErr);
		int32_t res = 0;
		if (ok)
		{
			wasmtime_val_raw_t slots[2] {};
			slots[0].i64 = kActorHandle;
			slots[1].i32 = 42;
			ok = CallUnchecked(ctx, fn, slots, 2, callErr);
			res = slots[0].i32;
		}
		const auto& actor = hostState.GetActor(kActorHandle);
		const bool scoreOk = (actor.propsI32.at(0) == 142);
		const bool healthOk = std::fabs(actor.propsF32.at(1) - 100.5f) < 1e-5f;
		const bool labelOk = (actor.propsStr.at(2) == "ARM64_Thor_142");
		const bool lwcOk =
			std::fabs(actor.locX - 1000255.75) < 1e-9 &&
			std::fabs(actor.locY - (-499865.25)) < 1e-9 &&
			std::fabs(actor.locZ - 32.875) < 1e-9;
		const bool logOk = !hostState.logs.empty() &&
			hostState.logs.back() == "FFI_OK:ARM64_Thor_142:Auth=1:X=1000255";
		const bool passed = ok && res == 143 && scoreOk && healthOk && labelOk && lwcOk && logOk;
		char detailBuf[256];
		std::snprintf(detailBuf, sizeof(detailBuf),
			"ret=%d score=%d health=%.1f label=%s loc=(%.2f,%.2f,%.3f) ffi_calls=%lld",
			res, actor.propsI32.at(0), actor.propsF32.at(1), actor.propsStr.at(2).c_str(),
			actor.locX, actor.locY, actor.locZ, static_cast<long long>(hostState.ffiCallCount));
		Record("host_ffi_and_lwc_double_precision", passed, ok ? std::string(detailBuf) : callErr);
	}

	// Check 9: 100k LCG compute exact bit-for-bit verification + ARM64 median timing
	double wasmCompute100kMedianMs = 0.0;
	double nativeCompute100kMedianMs = 0.0;
	int32_t finalLcgValue = 0;
	{
		constexpr int32_t kComputeIters = 100000;
		constexpr int32_t kTotalRounds = 15;
		constexpr int32_t kWarmupRounds = 3;

		wasmtime_func_t fn {};
		std::string callErr;
		bool ok = GetExportFunc(ctx, &instance, "verify_lcg_compute", fn, callErr);
		bool allMatched = ok;

		std::vector<double> wasmSamples;
		std::vector<double> nativeSamples;
		wasmSamples.reserve(kTotalRounds - kWarmupRounds);
		nativeSamples.reserve(kTotalRounds - kWarmupRounds);

		for (int32_t r = 0; r < kTotalRounds && ok; ++r)
		{
			const int32_t seed = 42 + r;
			const double tn0 = NowMs();
			volatile int32_t nativeVal = NativeLcgCompute(kComputeIters, seed);
			const double tnMs = NowMs() - tn0;

			wasmtime_val_raw_t slots[2] {};
			slots[0].i32 = kComputeIters;
			slots[1].i32 = seed;
			const double tw0 = NowMs();
			ok = CallUnchecked(ctx, fn, slots, 2, callErr);
			const double twMs = NowMs() - tw0;

			if (!ok || slots[0].i32 != nativeVal)
			{
				allMatched = false;
				break;
			}
			finalLcgValue = slots[0].i32;
			if (r >= kWarmupRounds)
			{
				nativeSamples.push_back(tnMs);
				wasmSamples.push_back(twMs);
			}
		}

		wasmCompute100kMedianMs = MedianOf(wasmSamples);
		nativeCompute100kMedianMs = MedianOf(nativeSamples);
		char detailBuf[256];
		std::snprintf(detailBuf, sizeof(detailBuf),
			"wasm_100k_median_ms=%.4f native_100k_median_ms=%.4f ratio=%.2fx final_acc=%d (0x%08x)",
			wasmCompute100kMedianMs, nativeCompute100kMedianMs,
			nativeCompute100kMedianMs > 0.0 ? (wasmCompute100kMedianMs / nativeCompute100kMedianMs) : 0.0,
			finalLcgValue, static_cast<uint32_t>(finalLcgValue));
		Record("lcg_compute_100k_exact_and_timing", allMatched, ok ? std::string(detailBuf) : callErr);
	}

	// Check 10: WasmGC allocation stress + explicit DRC GC cycle on ARM64
	double gcCollectMs = 0.0;
	{
		constexpr int32_t kStressCount = 4000;
		const int32_t expectedChecksum = NativeGcStressChecksum(kStressCount);
		wasmtime_func_t fn {};
		std::string callErr;
		bool ok = GetExportFunc(ctx, &instance, "verify_wasmgc_stress", fn, callErr);
		int32_t actualChecksum = 0;
		if (ok)
		{
			wasmtime_val_raw_t slots[1] {};
			slots[0].i32 = kStressCount;
			ok = CallUnchecked(ctx, fn, slots, 1, callErr);
			actualChecksum = slots[0].i32;
		}
		const double tGc0 = NowMs();
		wasmtime_error_t* gcErr = wasmtime_context_gc(ctx);
		gcCollectMs = NowMs() - tGc0;
		const bool gcOk = (gcErr == nullptr);
		if (gcErr)
		{
			callErr = ConsumeWasmtimeError(gcErr);
		}
		const bool passed = ok && gcOk && (actualChecksum == expectedChecksum);
		char detailBuf[256];
		std::snprintf(detailBuf, sizeof(detailBuf),
			"allocs=%d checksum=%d expected=%d gc_ms=%.4f",
			kStressCount, actualChecksum, expectedChecksum, gcCollectMs);
		Record("wasmgc_stress_and_drc_collect", passed, passed ? std::string(detailBuf) : (callErr.empty() ? std::string(detailBuf) : callErr));
	}

	wasmtime_linker_delete(linker);
	wasmtime_store_delete(store);
	wasmtime_module_delete(module);
	wasm_engine_delete(engine);

	int passedCount = 0;
	for (const auto& c : checks)
	{
		if (c.passed)
		{
			passedCount++;
		}
	}
	const int totalCount = static_cast<int>(checks.size());
	const bool allPassed = (passedCount == totalCount);

	if (jsonOutput)
	{
		std::printf("{\n");
		std::printf("  \"ok\": %s,\n", allPassed ? "true" : "false");
		std::printf("  \"passed\": %d,\n", passedCount);
		std::printf("  \"total\": %d,\n", totalCount);
		std::printf("  \"cwasm_bytes\": %zu,\n", cwasmBytes.size());
		std::printf("  \"zero_jit_deserialize_ms\": %.4f,\n", deserializeMs);
		std::printf("  \"instantiate_ms\": %.4f,\n", instantiateMs);
		std::printf("  \"lcg_100k_wasm_median_ms\": %.4f,\n", wasmCompute100kMedianMs);
		std::printf("  \"lcg_100k_native_median_ms\": %.4f,\n", nativeCompute100kMedianMs);
		std::printf("  \"lcg_100k_final_result\": %d,\n", finalLcgValue);
		std::printf("  \"drc_gc_collect_ms\": %.4f,\n", gcCollectMs);
		std::printf("  \"host_ffi_calls\": %lld,\n", static_cast<long long>(hostState.ffiCallCount));
		std::printf("  \"checks\": [\n");
		for (size_t i = 0; i < checks.size(); ++i)
		{
			std::printf("    {\"name\": \"%s\", \"passed\": %s, \"detail\": \"%s\"}%s\n",
				JsonEscape(checks[i].name).c_str(),
				checks[i].passed ? "true" : "false",
				JsonEscape(checks[i].detail).c_str(),
				(i + 1 < checks.size()) ? "," : "");
		}
		std::printf("  ]\n");
		std::printf("}\n");
	}
	else
	{
		std::printf("\nSUMMARY: %d/%d passed | Zero-JIT deserialize=%.4fms | Instantiate=%.4fms | 100k LCG ARM64: Wasm=%.4fms Native=%.4fms | DRC GC=%.4fms\n",
			passedCount, totalCount, deserializeMs, instantiateMs, wasmCompute100kMedianMs, nativeCompute100kMedianMs, gcCollectMs);
	}

	return allPassed ? 0 : 1;
}
