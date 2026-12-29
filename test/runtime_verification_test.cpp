/* Copyright (c) 2026 Fossilize Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include "volk.h"
#include "fossilize_feature_filter.hpp"
#include "fossilize_hasher.hpp"
#include "util/object_cache.hpp"
#include "spirv.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace Fossilize;

#define RV_CHECK(cond, msg)                                                              \
	do                                                                                   \
	{                                                                                    \
		if (!(cond))                                                                     \
		{                                                                                \
			fprintf(stderr, "RV VIOLATION at %s:%d: %s\n", __FILE__, __LINE__, (msg));   \
			return false;                                                                \
		}                                                                                \
	} while (0)

static void push_str_words(std::vector<uint32_t> &out, const char *s)
{
	size_t len = strlen(s) + 1;
	size_t words = (len + 3) / 4;
	size_t base = out.size();
	out.resize(base + words, 0);
	memcpy(&out[base], s, len);
}

static void push_op(std::vector<uint32_t> &out, spv::Op op, const std::vector<uint32_t> &operands)
{
	uint32_t count = uint32_t(operands.size() + 1);
	out.push_back((count << 16) | uint32_t(op));
	out.insert(out.end(), operands.begin(), operands.end());
}

static void push_op_str(std::vector<uint32_t> &out, spv::Op op, const char *s)
{
	size_t len = strlen(s) + 1;
	size_t words = (len + 3) / 4;
	out.push_back((uint32_t(words + 1) << 16) | uint32_t(op));
	push_str_words(out, s);
}

enum class WgMode
{
	None,
	StaticLocalSize,
	LocalSizeIdSpec,
	BuiltInWorkgroupSizeSpec,
};

static std::vector<uint32_t> build_spirv_module(spv::ExecutionModel model,
                                                uint32_t num_constants,
                                                WgMode wg_mode,
                                                const std::vector<spv::Capability> &caps,
                                                const std::vector<const char *> &exts,
                                                bool spec_id_before_builtin = false)
{
	std::vector<uint32_t> spv;
	spv.push_back(spv::MagicNumber);
	spv.push_back(0x00010300u);
	spv.push_back(0);
	spv.push_back(0);
	spv.push_back(0);

	for (auto cap : caps)
		push_op(spv, spv::OpCapability, { uint32_t(cap) });
	for (const char *ext : exts)
		push_op_str(spv, spv::OpExtension, ext);

	push_op(spv, spv::OpMemoryModel, { spv::AddressingModelLogical, spv::MemoryModelGLSL450 });

	const uint32_t id_main = 1;
	const uint32_t id_void = 2;
	const uint32_t id_fn_type = 3;
	const uint32_t id_u32 = 4;
	const uint32_t id_uvec3 = 5;
	const uint32_t id_label = 6;
	{
		std::vector<uint32_t> ep = { uint32_t(model), id_main };
		push_str_words(ep, "main");
		push_op(spv, spv::OpEntryPoint, ep);
	}

	uint32_t next_id = 7;
	uint32_t id_wg_x = 0, id_wg_y = 0, id_wg_z = 0, id_wg_vec = 0;

	if (model == spv::ExecutionModelFragment)
	{
		push_op(spv, spv::OpExecutionMode, { id_main, spv::ExecutionModeOriginUpperLeft });
	}
	else if (model == spv::ExecutionModelGLCompute)
	{
		if (wg_mode == WgMode::StaticLocalSize)
		{
			push_op(spv, spv::OpExecutionMode, { id_main, spv::ExecutionModeLocalSize, 64, 1, 1 });
		}
		else if (wg_mode == WgMode::LocalSizeIdSpec)
		{
			id_wg_x = next_id++;
			id_wg_y = next_id++;
			id_wg_z = next_id++;
			push_op(spv, spv::OpExecutionModeId, { id_main, spv::ExecutionModeLocalSizeId, id_wg_x, id_wg_y, id_wg_z });
		}
		else if (wg_mode == WgMode::BuiltInWorkgroupSizeSpec)
		{
			id_wg_x = next_id++;
			id_wg_y = next_id++;
			id_wg_z = next_id++;
			id_wg_vec = next_id++;
			push_op(spv, spv::OpExecutionMode, { id_main, spv::ExecutionModeLocalSize, 1, 1, 1 });
		}
	}

	if (wg_mode == WgMode::LocalSizeIdSpec)
	{
		push_op(spv, spv::OpDecorate, { id_wg_x, spv::DecorationSpecId, 0 });
		push_op(spv, spv::OpDecorate, { id_wg_y, spv::DecorationSpecId, 1 });
		push_op(spv, spv::OpDecorate, { id_wg_z, spv::DecorationSpecId, 2 });
	}
	else if (wg_mode == WgMode::BuiltInWorkgroupSizeSpec)
	{
		if (spec_id_before_builtin)
		{
			push_op(spv, spv::OpDecorate, { id_wg_x, spv::DecorationSpecId, 0 });
			push_op(spv, spv::OpDecorate, { id_wg_y, spv::DecorationSpecId, 1 });
			push_op(spv, spv::OpDecorate, { id_wg_z, spv::DecorationSpecId, 2 });
			push_op(spv, spv::OpDecorate, { id_wg_vec, spv::DecorationBuiltIn, spv::BuiltInWorkgroupSize });
		}
		else
		{
			push_op(spv, spv::OpDecorate, { id_wg_vec, spv::DecorationBuiltIn, spv::BuiltInWorkgroupSize });
			push_op(spv, spv::OpDecorate, { id_wg_x, spv::DecorationSpecId, 0 });
			push_op(spv, spv::OpDecorate, { id_wg_y, spv::DecorationSpecId, 1 });
			push_op(spv, spv::OpDecorate, { id_wg_z, spv::DecorationSpecId, 2 });
		}
	}

	push_op(spv, spv::OpTypeVoid, { id_void });
	push_op(spv, spv::OpTypeFunction, { id_fn_type, id_void });
	push_op(spv, spv::OpTypeInt, { id_u32, 32, 0 });
	push_op(spv, spv::OpTypeVector, { id_uvec3, id_u32, 3 });

	if (wg_mode == WgMode::LocalSizeIdSpec || wg_mode == WgMode::BuiltInWorkgroupSizeSpec)
	{
		push_op(spv, spv::OpSpecConstant, { id_u32, id_wg_x, 32 });
		push_op(spv, spv::OpSpecConstant, { id_u32, id_wg_y, 1 });
		push_op(spv, spv::OpSpecConstant, { id_u32, id_wg_z, 1 });
	}
	if (wg_mode == WgMode::BuiltInWorkgroupSizeSpec)
	{
		push_op(spv, spv::OpSpecConstantComposite, { id_uvec3, id_wg_vec, id_wg_x, id_wg_y, id_wg_z });
	}

	for (uint32_t i = 0; i < num_constants; i++)
		push_op(spv, spv::OpConstant, { id_u32, next_id++, i + 100 });

	push_op(spv, spv::OpFunction, { id_void, id_main, spv::FunctionControlMaskNone, id_fn_type });
	push_op(spv, spv::OpLabel, { id_label });
	push_op(spv, spv::OpReturn, {});
	push_op(spv, spv::OpFunctionEnd, {});

	spv[3] = next_id;
	return spv;
}

static bool verify_feature_filter_rv()
{
	const char *exts[] = {
		VK_EXT_MESH_SHADER_EXTENSION_NAME,
		VK_EXT_SHADER_SUBGROUP_PARTITIONED_EXTENSION_NAME,
	};

	VkPhysicalDeviceFeatures2 pdf2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	VkPhysicalDeviceProperties2 props2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	props2.properties.limits.maxComputeWorkGroupInvocations = 256;
	props2.properties.limits.maxComputeWorkGroupSize[0] = 256;
	props2.properties.limits.maxComputeWorkGroupSize[1] = 64;
	props2.properties.limits.maxComputeWorkGroupSize[2] = 16;

	FeatureFilter filter;
	RV_CHECK(filter.init(VK_API_VERSION_1_3, exts, 2, &pdf2, &props2), "FeatureFilter::init failed");

	// 1. Supported core-promoted, direct-extension, and alt-extension SPIR-V extensions
	auto spv_ok = build_spirv_module(
		spv::ExecutionModelFragment, 512, WgMode::None,
		{ spv::CapabilityShader },
		{
			"SPV_KHR_16bit_storage",                // core-promoted (1.1)
			"SPV_KHR_float_controls",               // core-promoted (1.2)
			"SPV_EXT_mesh_shader",                  // direct enabled extension
			"SPV_NV_shader_subgroup_partitioned",   // alt_vulkan_ext (VK_EXT_shader_subgroup_partitioned)
		});
	VkShaderModuleCreateInfo ci_ok = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci_ok.pCode = spv_ok.data();
	ci_ok.codeSize = spv_ok.size() * sizeof(uint32_t);
	RV_CHECK(filter.shader_module_is_supported(&ci_ok), "Supported SPIR-V extensions rejected");
	RV_CHECK(filter.register_shader_module_info((VkShaderModule)10, &ci_ok), "Fragment register failed");

	// 2. Unsupported SPIR-V extension & unsupported capability
	auto spv_bad_ext = build_spirv_module(
		spv::ExecutionModelFragment, 32, WgMode::None,
		{ spv::CapabilityShader },
		{ "SPV_KHR_ray_query" });
	VkShaderModuleCreateInfo ci_bad_ext = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci_bad_ext.pCode = spv_bad_ext.data();
	ci_bad_ext.codeSize = spv_bad_ext.size() * sizeof(uint32_t);
	RV_CHECK(!filter.shader_module_is_supported(&ci_bad_ext), "Unsupported SPIR-V extension accepted");

	auto spv_bad_cap = build_spirv_module(
		spv::ExecutionModelFragment, 32, WgMode::None,
		{ spv::CapabilityShader, spv::CapabilityFloat64 },
		{});
	VkShaderModuleCreateInfo ci_bad_cap = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci_bad_cap.pCode = spv_bad_cap.data();
	ci_bad_cap.codeSize = spv_bad_cap.size() * sizeof(uint32_t);
	RV_CHECK(!filter.shader_module_is_supported(&ci_bad_cap), "Unsupported capability Float64 accepted");

	// 3. BuiltInWorkgroupSize with SpecId appearing BEFORE BuiltInWorkgroupSize in OpDecorate
	auto spv_builtin_order = build_spirv_module(
		spv::ExecutionModelGLCompute, 512, WgMode::BuiltInWorkgroupSizeSpec,
		{ spv::CapabilityShader }, {}, true);
	VkShaderModuleCreateInfo ci_builtin = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci_builtin.pCode = spv_builtin_order.data();
	ci_builtin.codeSize = spv_builtin_order.size() * sizeof(uint32_t);
	RV_CHECK(filter.shader_module_is_supported(&ci_builtin), "BuiltInWorkgroupSize module rejected");
	RV_CHECK(filter.register_shader_module_info((VkShaderModule)20, &ci_builtin), "BuiltInWorkgroupSize register failed");

	VkSpecializationMapEntry map_entry = { 0, 0, sizeof(uint32_t) };
	uint32_t valid_x = 128, invalid_x = 512;
	VkSpecializationInfo spec_valid = { 1, &map_entry, sizeof(valid_x), &valid_x };
	VkSpecializationInfo spec_invalid = { 1, &map_entry, sizeof(invalid_x), &invalid_x };

	VkComputePipelineCreateInfo cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	cpci.stage.module = (VkShaderModule)20;
	cpci.stage.pName = "main";
	cpci.stage.pSpecializationInfo = &spec_valid;
	RV_CHECK(filter.compute_pipeline_is_supported(&cpci), "Valid BuiltInWorkgroupSize spec rejected");
	cpci.stage.pSpecializationInfo = &spec_invalid;
	RV_CHECK(!filter.compute_pipeline_is_supported(&cpci), "Oversized BuiltInWorkgroupSize spec accepted");
	filter.unregister_shader_module_info((VkShaderModule)20);

	// 4. Concurrent RV monitor: 4 threads registering, checking limits, and unregistering
	auto spv_spec = build_spirv_module(
		spv::ExecutionModelGLCompute, 256, WgMode::LocalSizeIdSpec,
		{ spv::CapabilityShader }, {});
	VkShaderModuleCreateInfo ci_spec = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci_spec.pCode = spv_spec.data();
	ci_spec.codeSize = spv_spec.size() * sizeof(uint32_t);

	std::atomic<bool> failed{ false };
	std::thread threads[4];
	for (int t = 0; t < 4; t++)
	{
		threads[t] = std::thread([&, t]() {
			for (int i = 0; i < 200; i++)
			{
				auto mod = (VkShaderModule)(uintptr_t)(1000 + t * 1000 + i);
				if (!filter.register_shader_module_info(mod, &ci_spec))
				{
					failed.store(true);
					return;
				}

				VkComputePipelineCreateInfo local_cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
				local_cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
				local_cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
				local_cpci.stage.module = mod;
				local_cpci.stage.pName = "main";

				local_cpci.stage.pSpecializationInfo = &spec_valid;
				if (!filter.compute_pipeline_is_supported(&local_cpci))
				{
					failed.store(true);
					return;
				}
				local_cpci.stage.pSpecializationInfo = &spec_invalid;
				if (filter.compute_pipeline_is_supported(&local_cpci))
				{
					failed.store(true);
					return;
				}

				filter.unregister_shader_module_info(mod);
			}
		});
	}
	for (auto &th : threads)
		th.join();
	RV_CHECK(!failed.load(), "Concurrent FeatureFilter RV invariant failed");

	return true;
}

static bool verify_object_cache_rv()
{
	ObjectCache<uint64_t> cache;
	const size_t target = 64;
	cache.set_target_size(target);

	// Shadow reference model (front = MRU, back = LRU)
	struct RefEntry
	{
		Hash hash;
		uint64_t val;
		size_t sz;
	};
	std::list<RefEntry> ref_lru;
	std::unordered_map<Hash, std::list<RefEntry>::iterator> ref_map;
	size_t ref_total_size = 0;

	uint32_t rng = 0x12345678u;
	auto next_rand = [&]() -> uint32_t {
		rng = rng * 1664525u + 1013904223u;
		return rng;
	};

	for (uint32_t step = 0; step < 5000; step++)
	{
		Hash h = 1 + (next_rand() % 40);
		uint32_t op = next_rand() % 10;

		if (op < 5) // find_object (includes repeated MRU head hits!)
		{
			if (op == 0 && !ref_lru.empty())
				h = ref_lru.front().hash; // explicitly force head-of-LRU hit

			auto got = cache.find_object(h);
			auto it = ref_map.find(h);
			if (it == ref_map.end())
			{
				RV_CHECK(!got.second, "ObjectCache found non-existent key");
			}
			else
			{
				RV_CHECK(got.second && got.first == it->second->val, "ObjectCache value mismatch");
				ref_lru.splice(ref_lru.begin(), ref_lru, it->second);
			}
		}
		else if (op < 9) // insert_object if absent
		{
			if (ref_map.find(h) == ref_map.end())
			{
				size_t sz = 1 + (next_rand() % 8);
				uint64_t val = h * 97 + step;
				cache.insert_object(h, val, sz);
				ref_lru.push_front({ h, val, sz });
				ref_map[h] = ref_lru.begin();
				ref_total_size += sz;
			}
		}
		else // prune_cache
		{
			std::vector<Hash> evicted;
			cache.prune_cache([&](Hash eh, uint64_t) { evicted.push_back(eh); });

			std::vector<Hash> ref_evicted;
			while (ref_total_size > target)
			{
				auto &back = ref_lru.back();
				ref_evicted.push_back(back.hash);
				ref_total_size -= back.sz;
				ref_map.erase(back.hash);
				ref_lru.pop_back();
			}

			RV_CHECK(evicted == ref_evicted, "ObjectCache prune eviction order diverged from LRU oracle");
			RV_CHECK(cache.get_current_total_size() <= target, "ObjectCache total_size exceeded target after prune");
		}

		RV_CHECK(cache.get_current_total_size() == ref_total_size, "ObjectCache total_size diverged from oracle");
		RV_CHECK(cache.get_current_object_count() == ref_map.size(), "ObjectCache object_count diverged from oracle");
	}

	cache.delete_cache([](Hash, uint64_t) {});
	RV_CHECK(cache.get_current_total_size() == 0, "ObjectCache total_size non-zero after delete_cache");
	RV_CHECK(cache.get_current_object_count() == 0, "ObjectCache object_count non-zero after delete_cache");
	return true;
}

static Hash ref_fnv1a_bytes(Hash init, const uint8_t *p, size_t n)
{
	Hash h = init;
	for (size_t i = 0; i < n; i++)
		h = (h * 0x100000001b3ull) ^ p[i];
	return h;
}

static Hash ref_fnv1a_u32(Hash init, const uint32_t *p, size_t count)
{
	Hash h = init;
	for (size_t i = 0; i < count; i++)
		h = (h * 0x100000001b3ull) ^ p[i];
	return h;
}

static Hash ref_fnv1a_str(Hash init, const char *s)
{
	Hash h = (init * 0x100000001b3ull) ^ 0xffu;
	while (*s)
		h = (h * 0x100000001b3ull) ^ uint8_t(*s++);
	return h;
}

static bool verify_hasher_rv()
{
	const Hash basis = 0xcbf29ce484222325ull;

	// Bytes (empty, small, large)
	std::vector<uint8_t> bytes(4099);
	for (size_t i = 0; i < bytes.size(); i++)
		bytes[i] = uint8_t((i * 73 + 29) & 0xff);

	for (size_t len : { size_t(0), size_t(1), size_t(7), size_t(64), bytes.size() })
	{
		Hasher h;
		h.data(bytes.data(), len);
		RV_CHECK(h.get() == ref_fnv1a_bytes(basis, bytes.data(), len), "Hasher::data<uint8_t> mismatch");
	}

	// u32 words
	std::vector<uint32_t> words(1024);
	for (size_t i = 0; i < words.size(); i++)
		words[i] = uint32_t(i * 2654435761u);
	{
		Hasher h;
		h.data(words.data(), words.size() * sizeof(uint32_t));
		RV_CHECK(h.get() == ref_fnv1a_u32(basis, words.data(), words.size()), "Hasher::data<uint32_t> mismatch");
	}

	// C-string & std::string (including high-bit signed chars)
	const char *samples[] = { "", "a", "main", "VK_KHR_dynamic_rendering", "\xff\x80\x01\x7f" };
	for (const char *s : samples)
	{
		Hasher h1, h2;
		h1.string(s);
		h2.string(std::string(s));
		Hash ref = ref_fnv1a_str(basis, s);
		RV_CHECK(h1.get() == ref, "Hasher::string(const char*) mismatch");
		RV_CHECK(h2.get() == ref, "Hasher::string(const std::string&) mismatch");
	}

	return true;
}

int main()
{
	if (!verify_feature_filter_rv())
		return EXIT_FAILURE;
	if (!verify_object_cache_rv())
		return EXIT_FAILURE;
	if (!verify_hasher_rv())
		return EXIT_FAILURE;

	printf("Runtime verification passed (FeatureFilter + ObjectCache + Hasher).\n");
	return EXIT_SUCCESS;
}
