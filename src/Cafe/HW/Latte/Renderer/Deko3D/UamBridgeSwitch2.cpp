// Switch 2 UamBridge: shaders compile at run time with libuam2rt from ouncebrew/uam2 (drako3d's UAM2: Mesa's NAK for
// the Switch 2's Ampere GPU), whose DKSH is complete as returned. Built into the uam library for the renderer and
// lsfg-deko3d alike.
//
// Modified for Cemu-NX2 NAS, 2026-12: the public libuam2rt takes SPIR-V rather than GLSL, so the GLSL both callers
// produce (SPIRV-Cross output) goes through glslang first. Bindings carry over unchanged (descriptor set 0).

#include "Cafe/HW/Latte/Renderer/Deko3D/UamBridge.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <uam2rt.h>

#if !defined(__SWITCH2__)
#error "UamBridgeSwitch2.cpp is only for the Switch 2 build"
#endif

static_assert(int(UamStage_Vertex) == int(Uam2rtStage_Vertex) && int(UamStage_TessControl) == int(Uam2rtStage_TessCtrl) &&
				  int(UamStage_TessEval) == int(Uam2rtStage_TessEval) && int(UamStage_Geometry) == int(Uam2rtStage_Geometry) &&
				  int(UamStage_Fragment) == int(Uam2rtStage_Fragment) && int(UamStage_Compute) == int(Uam2rtStage_Compute),
			  "uam2rt numbers the stages as uam");

namespace
{
	std::once_flag s_initialized;
	// (uam2rt shares one NAK compiler between callers)
	std::mutex s_compileMutex;

	// The callers free the log with free().
	char* CopyLog(const std::string& text)
	{
		char* log = static_cast<char*>(std::malloc(text.size() + 1));
		if (log)
			std::memcpy(log, text.c_str(), text.size() + 1);
		return log;
	}

	EShLanguage ToLanguage(int stage)
	{
		switch (stage)
		{
		case UamStage_TessControl: return EShLangTessControl;
		case UamStage_TessEval: return EShLangTessEvaluation;
		case UamStage_Geometry: return EShLangGeometry;
		case UamStage_Fragment: return EShLangFragment;
		case UamStage_Compute: return EShLangCompute;
		default: return EShLangVertex;
		}
	}

	bool GlslToSpirv(const char* glsl, int stage, std::vector<unsigned>& spirv, std::string& log)
	{
		const EShLanguage language = ToLanguage(stage);
		glslang::TShader shader(language);
		shader.setStrings(&glsl, 1);
		// (UAM2 defines DEKO3D as 200 for its own GLSL front end)
		shader.setPreamble("#define DEKO3D 200\n");
		shader.setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientVulkan, 100);
		shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
		shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
		const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
		if (!shader.parse(GetDefaultResources(), 450, false, messages))
		{
			log = std::string("GLSL to SPIR-V failed:\n") + shader.getInfoLog();
			return false;
		}
		glslang::TProgram program;
		program.addShader(&shader);
		if (!program.link(messages))
		{
			log = std::string("GLSL to SPIR-V link failed:\n") + program.getInfoLog();
			return false;
		}
		glslang::SpvOptions options;
		// (NAK optimizes; glslang's optimizer would only cost time)
		options.disableOptimizer = true;
		glslang::GlslangToSpv(*program.getIntermediate(language), spirv, &options);
		return !spirv.empty();
	}
} // namespace

void* UamCompileGlsl(const char* glsl, int stage, size_t* out_size, char** out_log)
{
	*out_size = 0;
	*out_log = nullptr;
	std::call_once(s_initialized, [] {
		glslang::InitializeProcess();
		uam2rt_init();
	});

	std::vector<unsigned> spirv;
	std::string error;
	if (!GlslToSpirv(glsl, stage, spirv, error))
	{
		*out_log = CopyLog(error);
		return nullptr;
	}

	size_t size = 0;
	char* log = nullptr;
	void* image;
	{
		std::lock_guard lock(s_compileMutex);
		// (uam2rt allocates the image and the log with malloc; the callers free them with free())
		image = uam2rt_compile_spirv(spirv.data(), spirv.size(), static_cast<Uam2rtStage>(stage), "main",
									 nullptr, 0, &size, &log);
	}
	*out_log = log;
	if (!image)
		return nullptr;
	*out_size = size;
	return image;
}
