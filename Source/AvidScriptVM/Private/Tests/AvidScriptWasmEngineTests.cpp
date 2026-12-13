#if WITH_DEV_AUTOMATION_TESTS

#include "AvidScriptWasmEngine.h"

#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptWasmEngineGcSmokeTest,
	"AvidScript.VM.WasmtimeGcAndCustomSection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptWasmEngineGcSmokeTest::RunTest(const FString& Parameters)
{
	// Minimal WasmGC binary:
	// - Custom section "avidscript2.test" = "{\"ok\":true}"
	// - Type 0: (struct (field (mut i32)))
	// - Type 1: (func (param i32) (result i32))
	// - Export "double_in_struct" -> allocates WasmGC struct(param0), reads field 0 twice, adds
	TArray<uint8> WasmBytes = {
		0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
		// Custom section: id=0, len=28, name="avidscript2.test" (16), payload="{\"ok\":true}" (11)
		0x00, 0x1c, 0x10,
		'a', 'v', 'i', 'd', 's', 'c', 'r', 'i', 'p', 't', '2', '.', 't', 'e', 's', 't',
		'{', '"', 'o', 'k', '"', ':', 't', 'r', 'u', 'e', '}',
		// Type section: 2 types (size=10)
		0x01, 0x0a, 0x02,
		0x5f, 0x01, 0x7f, 0x01,
		0x60, 0x01, 0x7f, 0x01, 0x7f,
		// Function section: 1 func (type 1)
		0x03, 0x02, 0x01, 0x01,
		// Export section: 1 export "double_in_struct" -> func 0
		0x07, 0x14, 0x01, 0x10,
		'd', 'o', 'u', 'b', 'l', 'e', '_', 'i', 'n', '_', 's', 't', 'r', 'u', 'c', 't',
		0x00, 0x00,
		// Code section: 1 body (section size=25, body size=23)
		0x0a, 0x19, 0x01, 0x17,
		0x01, 0x01, 0x63, 0x00, // local 1: (ref null 0)
		0x20, 0x00,             // local.get 0
		0xfb, 0x00, 0x00,       // struct.new 0
		0x22, 0x01,             // local.tee 1
		0xfb, 0x02, 0x00, 0x00, // struct.get 0 0
		0x20, 0x01,             // local.get 1
		0xfb, 0x02, 0x00, 0x00, // struct.get 0 0
		0x6a,                   // i32.add
		0x0b                    // end
	};

	FString CustomText;
	TestTrue(
		TEXT("ExtractCustomSectionUtf8 reads custom metadata"),
		FAvidScriptWasmEngine::ExtractCustomSectionUtf8(WasmBytes, TEXT("avidscript2.test"), CustomText));
	TestEqual(TEXT("Custom section text matches"), CustomText, FString(TEXT("{\"ok\":true}")));

	FString Error;
	FAvidScriptWasmEngineConfig Config;
	TSharedPtr<FAvidScriptWasmEngine> Engine = FAvidScriptWasmEngine::Create(Config, Error);
	TestTrue(FString::Printf(TEXT("Engine created (%s)"), *Error), Engine.IsValid());
	if (!Engine.IsValid())
	{
		return false;
	}

	TSharedPtr<FAvidScriptWasmModule> Module = Engine->CompileModule(WasmBytes, Error);
	TestTrue(FString::Printf(TEXT("WasmGC module compiled (%s)"), *Error), Module.IsValid());
	if (!Module.IsValid())
	{
		return false;
	}

	TUniquePtr<FAvidScriptWasmInstance> Instance = FAvidScriptWasmInstance::Instantiate(
		Module.ToSharedRef(),
		{},
		1000,
		Error);
	TestTrue(FString::Printf(TEXT("WasmGC instance created (%s)"), *Error), Instance.IsValid());
	if (!Instance.IsValid())
	{
		return false;
	}

	int32 Result = 0;
	const FAvidScriptWasmValue Arg = FAvidScriptWasmValue::MakeI32(21);
	TestTrue(
		FString::Printf(TEXT("CallExportI32 succeeds (%s)"), *Error),
		Instance->CallExportI32(TEXT("double_in_struct"), MakeArrayView(&Arg, 1), Result, Error));
	TestEqual(TEXT("WasmGC struct.new + struct.get returns 42"), Result, 42);

	TestTrue(FString::Printf(TEXT("CollectGarbage succeeds (%s)"), *Error), Instance->CollectGarbage(Error));
	return true;
}

#endif
