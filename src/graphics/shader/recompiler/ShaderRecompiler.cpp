// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.
// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

#include "graphics/shader/recompiler/ShaderRecompiler.h"
#include "graphics/shader/recompiler/Tessellation.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/switches.h"
#include "graphics/host_gpu/portability.h"
#include "graphics/shader/recompiler/backend/spirv/SpirvEmitter.h"
#include "graphics/shader/recompiler/backend/spirv/spirvCoordFix.h"
#include "graphics/shader/recompiler/frontend/cfg/ShaderCFG.h"
#include "graphics/shader/recompiler/frontend/decode/ShaderDecoder.h"
#include "graphics/shader/recompiler/frontend/translate/Translate.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/BindingLayout.h"
#include "graphics/shader/recompiler/ir/passes/ConstantPropagation.h"
#include "graphics/shader/recompiler/ir/passes/DeadCodeElimination.h"
#include "graphics/shader/recompiler/ir/passes/ExecSelectSinking.h"
#include "graphics/shader/recompiler/ir/passes/ReadLaneElimination.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/passes/ResourceTracking.h"
#include "graphics/shader/recompiler/ir/passes/ShaderInfoCollection.h"
#include "graphics/shader/recompiler/ir/passes/SsaRewrite.h"
#include "graphics/shader/shader.h"
#include "graphics/shader/shaderCompiler.h" // BuildStageStaticKey (cloud-27 03, iface v2)

#include <atomic>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_map>
#include <span>
#include <utility>
#include <vector>
#include <spirv-tools/optimizer.hpp>
#include <xxhash.h>

namespace Libs::Graphics::ShaderRecompiler {

namespace {

const char* GetDumpLabel(const CompileOptions& options) {
	return options.dump_label != nullptr ? options.dump_label : "ShaderRecompiler";
}

std::string MakeIrDump(std::string_view cfg, const IR::Program& ir) {
	std::string dump = "CFG:\n";
	dump += cfg;
	dump += "\nIR:\n";
	dump += fmt::format("mode={} scratch_dwords={}\n",
	                    ir.dispatcher_fallback ? "dispatcher" : "structured", ir.scratch_dwords);
	dump += IR::ProgramToString(ir);
	return dump;
}

const char* StageName(ShaderType stage) {
	switch (stage) {
		case ShaderType::Compute: return "CS";
		case ShaderType::Vertex: return "VS";
		case ShaderType::Local: return "LS";
		case ShaderType::TessellationControl: return "HS";
		case ShaderType::TessellationEvaluation: return "TES";
		case ShaderType::Mesh: return "MS";
		case ShaderType::Pixel: return "PS";
		default: return "unknown";
	}
}

void LogDispatcherFallback(const CompileOptions& options, const CFG::Graph& cfg, const char* phase) {
	const auto* block        = cfg.FindBlock(cfg.failure_block);
	const auto  start        = block != nullptr ? block->start_pc : UINT32_MAX;
	const auto  end          = block != nullptr ? block->end_pc : UINT32_MAX;
	const auto  predecessors = block != nullptr ? block->predecessors.size() : 0u;
	const auto  successors   = block != nullptr ? block->successors.size() : 0u;
	LOGF("%s CFG dispatcher fallback: stage=%s hash=0x%016" PRIx64
	     " phase=%s failure=%s block=%" PRIu32 " pc=0x%08" PRIx32 "..0x%08" PRIx32 " preds=%" PRIu64
	     " succs=%" PRIu64 " blocks=%" PRIu64 " loops=%" PRIu64 " back_edges=%" PRIu64
	     " reason=%s\n",
	     GetDumpLabel(options), StageName(options.stage), options.shader_hash, phase,
	     CFG::FailureKindToString(cfg.failure_kind).c_str(), cfg.failure_block, start, end,
	     static_cast<uint64_t>(predecessors), static_cast<uint64_t>(successors),
	     static_cast<uint64_t>(cfg.blocks.size()), static_cast<uint64_t>(cfg.natural_loops.size()),
	     static_cast<uint64_t>(cfg.back_edges.size()), cfg.unsupported_reason.c_str());
}

enum class EmbeddedFetchValueType {
	Unknown,
	Constant,
	AttribTable,
	Attrib,
	BufferTable,
	Buffer
};

struct EmbeddedFetchSgprInfo {
	EmbeddedFetchValueType type      = EmbeddedFetchValueType::Unknown;
	int                    attrib_id = 0;
	uint32_t               value     = 0;
};

using EmbeddedFetchVectorLanes = std::map<uint64_t, EmbeddedFetchSgprInfo>;

uint64_t EmbeddedFetchVectorLaneKey(uint32_t reg, uint32_t lane) {
	return (static_cast<uint64_t>(reg) << 32u) | lane;
}

uint32_t EmbeddedFetchLane(uint32_t lane, uint32_t wave_size) {
	return wave_size == 32 || wave_size == 64 ? lane % wave_size : lane;
}

void ClearEmbeddedFetchVectorLanes(EmbeddedFetchVectorLanes* lanes, uint32_t reg) {
	const auto first = lanes->lower_bound(EmbeddedFetchVectorLaneKey(reg, 0));
	const auto last  = lanes->lower_bound(EmbeddedFetchVectorLaneKey(reg + 1u, 0));
	lanes->erase(first, last);
}

bool IsDecodedSgpr(const Decoder::Operand& op) {
	return op.kind == Decoder::OperandKind::Sgpr || op.kind == Decoder::OperandKind::VccLo ||
	       op.kind == Decoder::OperandKind::VccHi;
}

uint32_t DecodedSgprReg(const Decoder::Operand& op) {
	switch (op.kind) {
		case Decoder::OperandKind::VccLo: return 106u;
		case Decoder::OperandKind::VccHi: return 107u;
		default: return op.reg;
	}
}

bool IsDecodedVgpr(const Decoder::Operand& op) {
	return op.kind == Decoder::OperandKind::Vgpr;
}

uint32_t DecodedDstSize(const Decoder::Instruction& inst) {
	return std::max(inst.data_dwords, 1u);
}

uint32_t EmbeddedFetchDstSize(const Decoder::Instruction& inst) {
	return inst.opcode == Decoder::Opcode::V_MAD_U64_U32 ? 2u : DecodedDstSize(inst);
}

void ClearEmbeddedFetchSgprs(std::array<EmbeddedFetchSgprInfo, 108>& sgprs,
                             const Decoder::Operand& dst, uint32_t size) {
	if (!IsDecodedSgpr(dst)) {
		return;
	}
	const auto register_id = DecodedSgprReg(dst);
	for (uint32_t i = 0; i < size && register_id + i < sgprs.size(); i++) {
		sgprs[register_id + i] = {};
	}
}

bool TryDecodedOperandConstant(const std::array<EmbeddedFetchSgprInfo, 108>& sgprs,
                               const Decoder::Operand& op, uint32_t& value) {
	switch (op.kind) {
		case Decoder::OperandKind::LiteralConstant:
		case Decoder::OperandKind::IntegerInlineConstant:
		case Decoder::OperandKind::FloatInlineConstant: value = op.value; return true;
		case Decoder::OperandKind::Null: value = 0; return true;
		default: break;
	}
	if (IsDecodedSgpr(op) && DecodedSgprReg(op) < sgprs.size() &&
	    sgprs[DecodedSgprReg(op)].type == EmbeddedFetchValueType::Constant) {
		value = sgprs[DecodedSgprReg(op)].value;
		return true;
	}
	return false;
}

bool TryDecodedSmemOffset(const std::array<EmbeddedFetchSgprInfo, 108>& sgprs,
                          const Decoder::Instruction& inst, uint32_t& raw_offset) {
	uint32_t base = 0;
	if (!TryDecodedOperandConstant(sgprs, inst.src1, base)) {
		return false;
	}
	const auto value = static_cast<uint64_t>(base) + inst.offset;
	if (value > 0xffffffffull) {
		return false;
	}
	raw_offset = static_cast<uint32_t>(value);
	return true;
}

bool IsEmbeddedFetchSLoad(const Decoder::Instruction& inst) {
	switch (inst.opcode) {
		case Decoder::Opcode::S_LOAD_DWORD:
		case Decoder::Opcode::S_LOAD_DWORDX2:
		case Decoder::Opcode::S_LOAD_DWORDX4:
		case Decoder::Opcode::S_LOAD_DWORDX8:
		case Decoder::Opcode::S_LOAD_DWORDX16: return true;
		default: return false;
	}
}

bool IsEmbeddedFetchBufferLoad(const Decoder::Instruction& inst) {
	switch (inst.opcode) {
		case Decoder::Opcode::BUFFER_LOAD_FORMAT_X:
		case Decoder::Opcode::BUFFER_LOAD_FORMAT_XY:
		case Decoder::Opcode::BUFFER_LOAD_FORMAT_XYZ:
		case Decoder::Opcode::BUFFER_LOAD_FORMAT_XYZW: return true;
		default: return false;
	}
}

bool IsEmbeddedFetchAttribPropagationAlu(const Decoder::Instruction& inst) {
	switch (inst.opcode) {
		case Decoder::Opcode::S_BFE_U32:
		case Decoder::Opcode::S_AND_B32:
		case Decoder::Opcode::S_ADD_I32:
		case Decoder::Opcode::S_ADD_U32:
		case Decoder::Opcode::S_LSHL_B32: return true;
		default: return false;
	}
}

int BufferTableAttribFromOffset(uint32_t raw_offset, int dword) {
	return static_cast<int>((raw_offset + static_cast<uint32_t>(dword) * 4u) / 16u);
}

Frontend::EmbeddedFetchPlan DetectEmbeddedVertexFetch(
    const Decoder::Program& decoded, const ShaderVertexInputInfo* input_info,
    uint32_t user_data_base, uint32_t user_data_count, uint32_t wave_size) {
	const uint32_t    vertex_index_reg   = input_info->logical_stage == ShaderType::Local ? 2u : 5u;
	const uint32_t    instance_index_reg = input_info->logical_stage == ShaderType::Local ? 5u : 8u;
	Frontend::EmbeddedFetchPlan data;
	data.loads.reserve(input_info->resources_num);
	int32_t vertex_offset_candidate   = -1;
	int32_t instance_offset_candidate = -1;
	bool    vertex_offset_conflict    = false;
	bool    instance_offset_conflict  = false;

	const int shift_regs = 8;
	const int attrib_reg = input_info->fetch_attrib_reg + shift_regs;
	const int buffer_reg = input_info->fetch_buffer_reg + shift_regs;

	std::array<EmbeddedFetchSgprInfo, 108> sgprs {};
	std::array<bool, 256>                 vgpr_is_index {};
	EmbeddedFetchVectorLanes               vector_lanes;
	const bool                             track_vector_lanes =
	    std::none_of(decoded.instructions.begin(), decoded.instructions.end(),
	                 [](const auto& inst) {
		                 return Decoder::IsDirectBranch(inst.opcode) ||
		                        inst.opcode == Decoder::Opcode::S_SETPC_B64;
	                 });

	if (attrib_reg >= 0 && attrib_reg < static_cast<int>(sgprs.size())) {
		sgprs[attrib_reg].type = EmbeddedFetchValueType::AttribTable;
	}
	if (attrib_reg + 1 >= 0 && attrib_reg + 1 < static_cast<int>(sgprs.size())) {
		sgprs[attrib_reg + 1].type = EmbeddedFetchValueType::AttribTable;
	}
	if (buffer_reg >= 0 && buffer_reg < static_cast<int>(sgprs.size())) {
		sgprs[buffer_reg].type = EmbeddedFetchValueType::BufferTable;
	}
	if (buffer_reg + 1 >= 0 && buffer_reg + 1 < static_cast<int>(sgprs.size())) {
		sgprs[buffer_reg + 1].type = EmbeddedFetchValueType::BufferTable;
	}

	for (const auto& inst: decoded.instructions) {
		// Fetch shaders accumulate the draw's vertex offset in v0. The PS5 NGG ABI
		// seeds S_NGG_VERTEX_INDEX in v5 and S_NGG_INSTANCE_INDEX in v8, then applies the
		// corresponding direct-draw offsets before fetching.
		const bool vertex_index_accumulator =
		    IsDecodedVgpr(inst.dst) &&
		    (inst.dst.reg == 0 || (user_data_base == 8 && inst.dst.reg == vertex_index_reg));
		const bool instance_index_accumulator =
		    IsDecodedVgpr(inst.dst) &&
		    (inst.dst.reg == (user_data_base == 8 ? instance_index_reg : 3u));
		uint32_t   sad_zero = 0;
		const bool index_offset_add =
		    (vertex_index_accumulator || instance_index_accumulator) && IsDecodedSgpr(inst.src0) &&
		    ((inst.opcode == Decoder::Opcode::V_ADD_I32 && IsDecodedVgpr(inst.src1) &&
		      inst.src1.reg == inst.dst.reg) ||
		     (user_data_base == 8 &&
		      (inst.dst.reg == vertex_index_reg || inst.dst.reg == instance_index_reg) &&
		      inst.opcode == Decoder::Opcode::V_SAD_U32 && IsDecodedVgpr(inst.src2) &&
		      inst.src2.reg == inst.dst.reg &&
		      TryDecodedOperandConstant(sgprs, inst.src1, sad_zero) && sad_zero == 0));
		if (data.loads.empty() && index_offset_add) {
			const auto reg = DecodedSgprReg(inst.src0);
			if (reg >= user_data_base && reg - user_data_base < user_data_count) {
				auto& candidate = vertex_index_accumulator ? vertex_offset_candidate
				                                           : instance_offset_candidate;
				auto& conflict  = vertex_index_accumulator ? vertex_offset_conflict
				                                           : instance_offset_conflict;
				if (candidate >= 0 && candidate != static_cast<int32_t>(reg)) {
					conflict = true;
				} else {
					candidate = static_cast<int32_t>(reg);
				}
			}
		}
		switch (inst.opcode) {
			case Decoder::Opcode::V_WRITELANE_B32: {
				uint32_t lane = 0;
				if (IsDecodedVgpr(inst.dst) && inst.dst.reg < vgpr_is_index.size()) {
					vgpr_is_index[inst.dst.reg] = false;
				}
				if (track_vector_lanes && IsDecodedVgpr(inst.dst) && IsDecodedSgpr(inst.src0) &&
				    DecodedSgprReg(inst.src0) < sgprs.size() &&
				    TryDecodedOperandConstant(sgprs, inst.src1, lane)) {
					vector_lanes[EmbeddedFetchVectorLaneKey(inst.dst.reg,
					                                        EmbeddedFetchLane(lane, wave_size))] =
					    sgprs[DecodedSgprReg(inst.src0)];
				} else if (IsDecodedVgpr(inst.dst)) {
					ClearEmbeddedFetchVectorLanes(&vector_lanes, inst.dst.reg);
				}
				break;
			}
			case Decoder::Opcode::V_READLANE_B32: {
				uint32_t lane = 0;
				if (track_vector_lanes && IsDecodedSgpr(inst.dst) &&
				    DecodedSgprReg(inst.dst) < sgprs.size() && IsDecodedVgpr(inst.src0) &&
				    TryDecodedOperandConstant(sgprs, inst.src1, lane)) {
					const auto found = vector_lanes.find(EmbeddedFetchVectorLaneKey(
					    inst.src0.reg, EmbeddedFetchLane(lane, wave_size)));
					sgprs[DecodedSgprReg(inst.dst)] =
					    found != vector_lanes.end() ? found->second : EmbeddedFetchSgprInfo {};
				} else if (IsDecodedSgpr(inst.dst)) {
					ClearEmbeddedFetchSgprs(sgprs, inst.dst, 1);
				}
				break;
			}
			case Decoder::Opcode::S_MOV_B32:
				if (IsDecodedSgpr(inst.dst) && IsDecodedSgpr(inst.src0) &&
				    DecodedSgprReg(inst.src0) < sgprs.size()) {
					sgprs[DecodedSgprReg(inst.dst)] = sgprs[DecodedSgprReg(inst.src0)];
				} else if (IsDecodedSgpr(inst.dst)) {
					uint32_t value = 0;
					if (TryDecodedOperandConstant(sgprs, inst.src0, value)) {
						auto& dst = sgprs[DecodedSgprReg(inst.dst)];
						dst.type  = EmbeddedFetchValueType::Constant;
						dst.value = value;
					} else {
						ClearEmbeddedFetchSgprs(sgprs, inst.dst, 1);
					}
				}
				break;
			case Decoder::Opcode::S_MOVK_I32:
				if (IsDecodedSgpr(inst.dst)) {
					auto& dst = sgprs[DecodedSgprReg(inst.dst)];
					dst.type  = EmbeddedFetchValueType::Constant;
					dst.value = inst.src0.value;
				}
				break;
			default:
				if (IsEmbeddedFetchSLoad(inst)) {
					if (IsDecodedSgpr(inst.src0) && DecodedSgprReg(inst.src0) < sgprs.size() &&
					    sgprs[DecodedSgprReg(inst.src0)].type ==
					        EmbeddedFetchValueType::AttribTable) {
						uint32_t raw_offset = 0;
						if (TryDecodedSmemOffset(sgprs, inst, raw_offset)) {
							const auto register_id = DecodedSgprReg(inst.dst);
							const int  index       = static_cast<int>(raw_offset / 4u);
							for (uint32_t i = 0;
							     i < DecodedDstSize(inst) && register_id + i < sgprs.size(); i++) {
								auto& dst        = sgprs[register_id + i];
								dst.type         = EmbeddedFetchValueType::Attrib;
								dst.attrib_id    = index + static_cast<int>(i);
							}
						} else {
							ClearEmbeddedFetchSgprs(sgprs, inst.dst, DecodedDstSize(inst));
						}
					} else if (IsDecodedSgpr(inst.src0) &&
					           DecodedSgprReg(inst.src0) < sgprs.size() &&
					           sgprs[DecodedSgprReg(inst.src0)].type ==
					               EmbeddedFetchValueType::BufferTable) {
						const auto register_id = DecodedSgprReg(inst.dst);
						uint32_t   raw_offset  = 0;
						if (TryDecodedSmemOffset(sgprs, inst, raw_offset)) {
							for (uint32_t i = 0;
							     i < DecodedDstSize(inst) && register_id + i < sgprs.size(); i++) {
								auto& dst = sgprs[register_id + i];
								dst.type  = EmbeddedFetchValueType::Buffer;
								dst.attrib_id =
								    BufferTableAttribFromOffset(raw_offset, static_cast<int>(i));
							}
						} else if (IsDecodedSgpr(inst.src1) &&
						           DecodedSgprReg(inst.src1) < sgprs.size() &&
						           sgprs[DecodedSgprReg(inst.src1)].type ==
						               EmbeddedFetchValueType::Attrib &&
						           (inst.offset & 0x3u) == 0) {
							for (uint32_t i = 0;
							     i < DecodedDstSize(inst) && register_id + i < sgprs.size(); i++) {
								auto& dst        = sgprs[register_id + i];
								dst.type         = EmbeddedFetchValueType::Buffer;
								dst.attrib_id    = sgprs[DecodedSgprReg(inst.src1)].attrib_id;
							}
						} else {
							ClearEmbeddedFetchSgprs(sgprs, inst.dst, DecodedDstSize(inst));
						}
					} else {
						ClearEmbeddedFetchSgprs(sgprs, inst.dst, DecodedDstSize(inst));
					}
				} else if (inst.opcode == Decoder::Opcode::V_CNDMASK_B32) {
					if (IsDecodedVgpr(inst.dst) && inst.dst.reg < vgpr_is_index.size()) {
						ClearEmbeddedFetchVectorLanes(&vector_lanes, inst.dst.reg);
					}
					if (IsDecodedVgpr(inst.dst) && inst.dst.reg < vgpr_is_index.size() &&
					    IsDecodedVgpr(inst.src0) && inst.src0.reg == instance_index_reg &&
					    IsDecodedVgpr(inst.src1) && inst.src1.reg == vertex_index_reg) {
						vgpr_is_index[inst.dst.reg] = true;
					}
				} else if (IsEmbeddedFetchAttribPropagationAlu(inst)) {
					if (IsDecodedSgpr(inst.dst) && IsDecodedSgpr(inst.src0) &&
					    DecodedSgprReg(inst.src0) < sgprs.size() &&
					    sgprs[DecodedSgprReg(inst.src0)].type == EmbeddedFetchValueType::Attrib) {
						sgprs[DecodedSgprReg(inst.dst)] = sgprs[DecodedSgprReg(inst.src0)];
					} else if (IsDecodedSgpr(inst.dst)) {
						uint32_t src0 = 0;
						uint32_t src1 = 0;
						if (TryDecodedOperandConstant(sgprs, inst.src0, src0) &&
						    TryDecodedOperandConstant(sgprs, inst.src1, src1)) {
							auto& dst = sgprs[DecodedSgprReg(inst.dst)];
							dst.type  = EmbeddedFetchValueType::Constant;
							switch (inst.opcode) {
								case Decoder::Opcode::S_AND_B32: dst.value = src0 & src1; break;
								case Decoder::Opcode::S_LSHL_B32:
									dst.value = src0 << (src1 & 31u);
									break;
								case Decoder::Opcode::S_BFE_U32:
									dst.value = src0 >> (src1 & 31u);
									break;
								default: dst.value = src0 + src1; break;
							}
						} else {
							ClearEmbeddedFetchSgprs(sgprs, inst.dst, 1);
						}
					}
				} else if (IsEmbeddedFetchBufferLoad(inst)) {
					if (IsDecodedVgpr(inst.src0) && inst.src0.reg < vgpr_is_index.size() &&
					    vgpr_is_index[inst.src0.reg] &&
					    IsDecodedSgpr(inst.src1) && DecodedSgprReg(inst.src1) < sgprs.size() &&
					    sgprs[DecodedSgprReg(inst.src1)].type == EmbeddedFetchValueType::Buffer) {
						const auto& buffer = sgprs[DecodedSgprReg(inst.src1)];
						if (data.loads.empty()) {
							if (!vertex_offset_conflict) {
								data.vertex_offset_sgpr = vertex_offset_candidate;
							}
							if (!instance_offset_conflict) {
								data.instance_offset_sgpr = instance_offset_candidate;
							}
						}
						auto& load        = data.loads.emplace_back();
						load.pc           = inst.pc;
						load.attrib_id    = buffer.attrib_id;
						load.components   = DecodedDstSize(inst);
					}
				}
				break;
		}
		if (inst.opcode == Decoder::Opcode::V_MOVRELD_B32) {
			vector_lanes.clear();
		} else if (inst.opcode != Decoder::Opcode::V_WRITELANE_B32 && IsDecodedVgpr(inst.dst)) {
			for (uint32_t i = 0;
			     i < EmbeddedFetchDstSize(inst) && inst.dst.reg + i < vgpr_is_index.size();
			     i++) {
				ClearEmbeddedFetchVectorLanes(&vector_lanes, inst.dst.reg + i);
			}
		}
	}

	return data;
}

Decoder::Program DecodeFusedProgram(std::span<const uint32_t> front, std::span<const uint32_t> back,
                                    std::vector<uint32_t>& joined_code) {
	EXIT_IF(back.empty());
	auto       result      = Decoder::DecodeFrontProgram(front);
	const auto front_words = static_cast<uint32_t>(result.code.size());
	joined_code.assign(result.code.begin(), result.code.end());
	joined_code.insert(joined_code.end(), back.begin(), back.end());
	// The merged-stage ABI passes the back shader in s[6:7]. Give that handoff an
	// ordinary CFG edge, retaining both bodies in one register and LDS lifetime.
	joined_code[front_words - 1u] = 0xbf820000u; // s_branch to the following instruction
	result.instructions.back()    = {};
	Decoder::DecodeInstruction(joined_code, front_words - 1u, result.instructions.back());
	Decoder::Program back_program;
	Decoder::DecodeProgram(back, back_program);
	const auto back_pc = front_words * sizeof(uint32_t);
	for (auto& inst: back_program.instructions) {
		// A back-stage PC-relative data reference requires its guest code address.
		EXIT_NOT_IMPLEMENTED(inst.opcode == Decoder::Opcode::S_GETPC_B64);
		inst.pc += back_pc;
		inst.branch_target += back_pc;
		result.instructions.push_back(std::move(inst));
	}
	result.code = joined_code;
	return result;
}

} // namespace

static std::atomic<bool> g_hardware_storage_buffer_bounds {false};

void SetHardwareStorageBufferBounds(bool enabled) {
	g_hardware_storage_buffer_bounds.store(enabled, std::memory_order_relaxed);
}

bool HardwareStorageBufferBounds() {
	return g_hardware_storage_buffer_bounds.load(std::memory_order_relaxed);
}

static std::atomic<bool> g_uniform_buffers_supported {false};

void SetUniformBuffersSupported(bool supported) {
	g_uniform_buffers_supported.store(supported, std::memory_order_relaxed);
}

bool UniformBuffersEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_UNIFORM_BUFFERS");
		const bool  on   = text != nullptr && text[0] == '1';
		if (on) Log::WriteToConsoleAndLog("shader-recompiler: KYTY_UNIFORM_BUFFERS=1 enabled\n");
		return on;
	}();
	return enabled && HardwareStorageBufferBounds() &&
	       g_uniform_buffers_supported.load(std::memory_order_relaxed);
}

static std::atomic<bool> g_table_mode {false};

void SetTableMode(bool enabled) {
	g_table_mode.store(enabled, std::memory_order_relaxed);
}

bool TableMode() {
	return g_table_mode.load(std::memory_order_relaxed);
}

bool FloatStoreClampEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_FLOAT_STORE_CLAMP");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

static std::atomic<bool> g_denorm_flush_f32 {false};

void SetDenormFlushF32(bool enabled) {
	g_denorm_flush_f32.store(enabled, std::memory_order_relaxed);
}

bool DenormFlushF32() {
	static const bool allowed = [] {
		const char* text = KYTY_GETENV("KYTY_DENORM_FLUSH");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return allowed && g_denorm_flush_f32.load(std::memory_order_relaxed);
}

bool CompareFlushFold() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_COMPARE_FOLD");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

// A shader switch's value: "1" every shader; "cs" / "vs" / "ps" that stage; else hash prefixes
// "a,b,...". Unset or "0": none.
static bool ShaderSwitchSelects(const std::string& text, uint64_t shader_hash, ShaderType stage) {
	if (text.empty() || text == "0") return false;
	if (text == "1") return true;
	if (text == "cs") return stage == ShaderType::Compute;
	if (text == "vs") return stage == ShaderType::Vertex;
	if (text == "ps") return stage == ShaderType::Pixel;
	char hex[17];
	std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(shader_hash));
	for (size_t start = 0; start < text.size();) {
		const auto end    = std::min(text.find(',', start), text.size());
		const auto prefix = std::string_view(text).substr(start, end - start);
		if (!prefix.empty() && std::string_view(hex).starts_with(prefix)) return true;
		start = end + 1;
	}
	return false;
}

static std::string ShaderSwitchText(const char* name) {
	const char* value = KYTY_GETENV(name);
	return value != nullptr ? value : "";
}

bool ScalarClampOnly(uint64_t shader_hash, ShaderType stage) {
	static const std::string text = ShaderSwitchText("KYTY_SCALAR_CLAMP");
	return ShaderSwitchSelects(text, shader_hash, stage);
}

bool RelaxedFloat(uint64_t shader_hash, ShaderType stage) {
	static const std::string text = [] {
		auto value = ShaderSwitchText("KYTY_RELAXED_FLOAT");
		std::printf("shader-recompiler: KYTY_RELAXED_FLOAT=%s\n", value.empty() ? "0" : value.c_str());
		return value;
	}();
	return ShaderSwitchSelects(text, shader_hash, stage);
}

bool UniformScalars(uint64_t shader_hash, ShaderType stage) {
	static const std::string text = [] {
		auto v = ShaderSwitchText("KYTY_UNIFORM_SCALARS");
		if (!v.empty() && v != "0") {
			Log::WriteToConsoleAndLog(fmt::format("shader-recompiler: KYTY_UNIFORM_SCALARS={} enabled\n", v));
		}
		return v;
	}();
	return ShaderSwitchSelects(text, shader_hash, stage);
}

// KYTY_POST_SPEC_CONSTPROP=1: run ConstantPropagation + ResolveControlFlowIdentities after
// ApplyResourceSpecialization to fold constants exposed by baked strides/formats/swizzles.
static bool PostSpecConstPropEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_POST_SPEC_CONSTPROP");
		const bool  on   = text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
		if (on) Log::WriteToConsoleAndLog("shader-recompiler: KYTY_POST_SPEC_CONSTPROP=1 enabled\n");
		return on;
	}();
	return enabled;
}

// KYTY_SPIRV_OPT=1|light|perf: run a lightweight (or full -O) spirv-opt pass on non-replaced
// modules to cut dead temporaries / VGPR pressure. Fail-safe: keeps original SPIR-V on failure.
enum class SpirvOptMode : uint8_t { Off, Light, Perf };

static SpirvOptMode GetSpirvOptMode() {
	static const SpirvOptMode mode = [] {
		const char* text = KYTY_GETENV("KYTY_SPIRV_OPT");
		if (text == nullptr || text[0] == '\0' || std::strcmp(text, "0") == 0) {
			return SpirvOptMode::Off;
		}
		if (std::strcmp(text, "perf") == 0 || std::strcmp(text, "O") == 0) {
			Log::WriteToConsoleAndLog("shader-recompiler: KYTY_SPIRV_OPT=perf enabled\n");
			return SpirvOptMode::Perf;
		}
		Log::WriteToConsoleAndLog("shader-recompiler: KYTY_SPIRV_OPT=light enabled\n");
		return SpirvOptMode::Light;
	}();
	return mode;
}

static void RunLightweightSpirvOpt(std::vector<uint32_t>& spirv, SpirvOptMode mode) {
	if (mode == SpirvOptMode::Off || spirv.empty()) return;
	spvtools::Optimizer opt(SPV_ENV_VULKAN_1_3);
	if (mode == SpirvOptMode::Perf) {
		opt.RegisterPerformancePasses();
	} else {
		opt.RegisterPass(spvtools::CreateDeadBranchElimPass());
		opt.RegisterPass(spvtools::CreateEliminateDeadConstantPass());
		opt.RegisterPass(spvtools::CreateLocalAccessChainConvertPass());
		opt.RegisterPass(spvtools::CreateLocalSingleBlockLoadStoreElimPass());
		opt.RegisterPass(spvtools::CreateLocalSingleStoreElimPass());
		opt.RegisterPass(spvtools::CreateSimplificationPass());
		opt.RegisterPass(spvtools::CreateCCPPass());
		opt.RegisterPass(spvtools::CreateRedundancyEliminationPass());
		opt.RegisterPass(spvtools::CreateVectorDCEPass());
		opt.RegisterPass(spvtools::CreateDeadInsertElimPass());
		opt.RegisterPass(spvtools::CreateAggressiveDCEPass());
	}
	std::vector<uint32_t> optimized;
	if (opt.Run(spirv.data(), spirv.size(), &optimized) && !optimized.empty()) {
		spirv = std::move(optimized);
	}
}

static std::atomic<bool> g_native_float16 {false};

void SetNativeFloat16(bool enabled) {
	g_native_float16.store(enabled, std::memory_order_relaxed);
}

bool NativeFloat16() {
	static const bool allowed = [] {
		const char* text = KYTY_GETENV("KYTY_NATIVE_FP16");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return allowed && g_native_float16.load(std::memory_order_relaxed);
}

static std::atomic<bool> g_amd_host {false};

void SetAmdHost(bool enabled) {
	const char* text = KYTY_GETENV("KYTY_AMD_SHADERS");
	g_amd_host.store(enabled && (text == nullptr || std::strcmp(text, "0") != 0),
	                 std::memory_order_relaxed);
}

bool AmdHost() {
	return g_amd_host.load(std::memory_order_relaxed);
}

static std::atomic<bool> g_fragment_barycentric {true};

void SetFragmentBarycentric(bool enabled) {
	g_fragment_barycentric.store(enabled, std::memory_order_relaxed);
}

bool FragmentBarycentric() {
	return g_fragment_barycentric.load(std::memory_order_relaxed);
}

// KYTY_DEBUG_NO_SELECT_SINKING=1: keeps every VGPR write's EXEC select (A/B runs).
static bool ExecSelectSinkingEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_NO_SELECT_SINKING") == nullptr;
	return enabled;
}

// KYTY_DEBUG_DUMP_SPIRV=<hash>[,<hash>...]: the shaders whose RDNA2 code and SPIR-V get dumped.
static bool DumpRequested(uint64_t shader_hash) {
	static const Common::Switches::HashList hashes {KYTY_GETENV("KYTY_DEBUG_DUMP_SPIRV")};
	return hashes.Contains(shader_hash);
}

// KYTY_SHADER_REPLACE=<dir>: hand-written SPIR-V for guest shaders (off when unset).
// <dir>\<shader hash>_<xxh3>.spv replaces the module only when the translation's own XXH3-64 (the
// bench's spirv_xxh3 column) is <xxh3>: a replacement keeps that translation's descriptor bindings
// and push-constant words, so any translator change leaves the translation in place (logged).
// Computes a 64-bit interface fingerprint invariant to host_subgroup_size: descriptor bindings
// (slot, kind, resource count), push/shader-data word layout, dirty-track layout, and guest
// workgroup/LDS shape. Enables wave-agnostic replacements to match wave64-host translations.
static bool ReplacePortableV2Enabled() {
	static const bool enabled = [] {
		const char* v = KYTY_GETENV("KYTY_REPLACE_PORTABLE_V2");
		const bool  on = v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0;
		if (on) {
			Log::WriteToConsoleAndLog("shader-replace: KYTY_REPLACE_PORTABLE_V2=1 enabled "
			                          "(iface v2 + capability fallback + fragment required_subgroup)\n");
		}
		return on;
	}();
	return enabled;
}

static uint64_t ComputeInterfaceFingerprint(const IR::Program& ir, ShaderStageInputInfo input,
                                            bool portable_v2) {
	std::vector<uint32_t> words;
	words.reserve(128);
	words.push_back(portable_v2 ? 2u : 1u); // fingerprint schema version
	words.push_back(static_cast<uint32_t>(ir.stage));
	words.push_back(ir.bindings.push_data_start_dword);
	words.push_back(ir.bindings.UsesPushData() ? 1u : 0u);
	words.push_back(ir.bindings.ShaderDataDwords());
	words.push_back(ir.bindings.memory_offset_dword);
	words.push_back(ir.bindings.dispatch_thread_dword);
	words.push_back(ir.bindings.track ? 1u : 0u);
	words.push_back(ir.bindings.track ? ir.bindings.TrackDword() : UINT32_MAX);
	words.push_back(ir.bindings.table ? 1u : 0u);
	words.push_back(static_cast<uint32_t>(ir.bindings.user_data_registers.size()));
	for (const auto reg: ir.bindings.user_data_registers) {
		words.push_back(reg);
	}
	words.push_back(static_cast<uint32_t>(ir.bindings.buffer_strides.size()));
	for (const auto idx: ir.bindings.buffer_strides) {
		words.push_back(idx);
	}
	if (portable_v2) {
		words.push_back(static_cast<uint32_t>(ir.bindings.buffer_formats.size()));
		for (const auto idx: ir.bindings.buffer_formats) {
			words.push_back(idx);
		}
	}
	words.push_back(static_cast<uint32_t>(ir.bindings.descriptors.size()));
	for (const auto& b: ir.bindings.descriptors) {
		words.push_back(IR::NativeBinding(ir.stage, b.kind));
		words.push_back(static_cast<uint32_t>(b.kind));
		words.push_back(static_cast<uint32_t>(b.resources.size()));
	}
	if (const auto* wg = ShaderWorkgroupInput(ir.stage, input); wg != nullptr) {
		words.push_back(wg->threads_num[0]);
		words.push_back(wg->threads_num[1]);
		words.push_back(wg->threads_num[2]);
		words.push_back(wg->wave_size);
		words.push_back(wg->lds_size_dwords);
	}
	if (ir.stage == ShaderType::Compute && input.compute != nullptr) {
		words.push_back(input.compute->lds_storage ? 1u : 0u);
		words.push_back(input.compute->dispatch_thread_dimensions ? 1u : 0u);
	}
	if (portable_v2 && ir.stage == ShaderType::Pixel && input.pixel != nullptr) {
		std::vector<uint32_t> pixel_key;
		auto                  pixel = *input.pixel;
		pixel.ps_early_z_forced     = false; // added after the replacement (ForceEarlyFragmentTests)
		BuildStageStaticKey(pixel, pixel_key);
		words.push_back(static_cast<uint32_t>(pixel_key.size()));
		words.insert(words.end(), pixel_key.begin(), pixel_key.end());
	}
	return XXH3_64bits(words.data(), words.size() * sizeof(uint32_t));
}

static bool ApplyShaderReplacement(IR::Program& ir, ShaderStageInputInfo input,
                                   std::vector<uint32_t>& spirv) {
	static const char* const dir_text = KYTY_GETENV("KYTY_SHADER_REPLACE");
	if (dir_text == nullptr || *dir_text == 0) [[likely]] {
		return false;
	}
	const uint64_t shader_hash = ir.shader_hash;
	// The shaders with any replacement file (exact-bytes or interface-keyed).
	static const std::set<uint64_t> listed = [] {
		std::set<uint64_t> hashes;
		std::error_code    error;
		for (const auto& entry: std::filesystem::directory_iterator(dir_text, error)) {
			const auto name = entry.path().filename().string();
			if (name.size() >= 17 && name[16] == '_' && name.ends_with(".spv")) {
				hashes.insert(std::strtoull(name.substr(0, 16).c_str(), nullptr, 16));
			}
		}
		return hashes;
	}();
	if (!listed.contains(shader_hash)) {
		return false;
	}
	const bool portable_v2 = ReplacePortableV2Enabled();
	const auto translated  = XXH3_64bits(spirv.data(), spirv.size() * sizeof(uint32_t));
	const auto exact_path  = std::filesystem::path(dir_text) /
	                         fmt::format("{:016x}_{:016x}.spv", shader_hash, translated);
	const auto iface       = ComputeInterfaceFingerprint(ir, input, portable_v2);
	const auto iface_path  = std::filesystem::path(dir_text) /
	                         fmt::format("{:016x}_iface_{:016x}.spv", shader_hash, iface);

	const std::array<std::pair<std::filesystem::path, const char*>, 2> candidates {{
	    {exact_path, "exact"},
	    {iface_path, "iface"},
	}};
	bool any_skipped = false;
	for (const auto& [cand_path, match_kind]: candidates) {
		std::error_code ec;
		if (!std::filesystem::is_regular_file(cand_path, ec)) {
			continue;
		}
		std::ifstream     file(cand_path, std::ios::binary);
		std::vector<char> bytes;
		if (file) {
			bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		}
		uint32_t magic = 0;
		if (bytes.size() >= 20) {
			std::memcpy(&magic, bytes.data(), sizeof(magic));
		}
		if (bytes.size() < 20 || bytes.size() % 4u != 0 || magic != 0x07230203u) {
			if (!portable_v2) break;
			continue;
		}
		Portability::ReplacementMeta meta {};
		const auto meta_path = cand_path.parent_path() / (cand_path.stem().string() + ".meta");
		(void)Portability::ParseReplacementMeta(meta_path.string(), meta);
		std::string reject_reason;
		const bool  allow_compute  = ir.stage == ShaderType::Compute;
		const bool  allow_fragment = portable_v2 && ir.stage == ShaderType::Pixel;
		if (!Portability::ReplacementCompatible(meta, &reject_reason, allow_compute, allow_fragment)) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "shader-replace: {:016x} skipped ({}): {}\n",
			    shader_hash, match_kind, reject_reason));
			any_skipped = true;
			// With KYTY_REPLACE_PORTABLE_V2=1, a capability-rejected exact .spv falls back to _iface_.
			if (!portable_v2) return false;
			continue;
		}
		spirv.resize(bytes.size() / 4u);
		std::memcpy(spirv.data(), bytes.data(), bytes.size());
		// Compute and (with v2) fragment pipelines request this size where the host supports it.
		ir.required_subgroup = meta.required_subgroup;
		// iface is host-subgroup invariant: a 3090 log names the _iface_ files for AMD hosts.
		Log::WriteToConsoleAndLog(fmt::format(
		    "shader-replace: {:016x} translation {:016x} ({}) -> {} iface {:016x} subgroup {}\n",
		    shader_hash, translated, match_kind, cand_path.filename().string(), iface,
		    meta.required_subgroup));
		return true;
	}
	if (!any_skipped) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "shader-replace: {:016x} kept: no valid replacement for translation {:016x} (iface {:016x})\n",
		    shader_hash, translated, iface));
	}
	return false;
}

// The picture-coordinate fix of spirvCoordFix.h (issue #43: on a Radeon RX 580 the last compute step of the frame
// drew one diagonal line; a player's card showed the full picture with exactly this change).
// KYTY_PACKED_COORD_FIX unset: that one program, on Radeon cards from before the RX 5000 series with AMD's driver.
// =all: every program on every card (to try it on another card or another program). =0: never.
// It runs behind the replacement lookup, which goes by the plain translation, so no replacement file changes its name.
static bool PackedCoordFixWanted(uint64_t shader_hash, ShaderType stage) {
	static const int mode = [] {
		const char* text = KYTY_GETENV("KYTY_PACKED_COORD_FIX");
		if (text == nullptr || text[0] == '\0') return 1;
		if (std::strcmp(text, "0") == 0) return 0;
		return std::strcmp(text, "all") == 0 ? 2 : 1;
	}();
	if (mode != 1) {
		return mode == 2;
	}
	return stage == ShaderType::Compute && shader_hash == 0x1959d76251878d1dull && Portability::IsAmdFixedWave64();
}

// ps_early_z_forced: the execution mode goes behind the module's entry point, whichever module it is.
static void ForceEarlyFragmentTests(std::vector<uint32_t>& spirv) {
	size_t   behind = 0;
	uint32_t main   = 0;
	for (size_t word = 5; word < spirv.size();) {
		const uint32_t count  = spirv[word] >> 16u;
		const uint32_t opcode = spirv[word] & 0xffffu;
		if (count == 0u || word + count > spirv.size() || opcode == 54u /* OpFunction */) {
			break;
		}
		if (opcode == 15u /* OpEntryPoint */ && count >= 3u) {
			main   = spirv[word + 2u];
			behind = word + count;
		} else if (opcode == 16u /* OpExecutionMode */ && count >= 3u &&
		           spirv[word + 2u] == 9u /* EarlyFragmentTests */) {
			return;
		}
		word += count;
	}
	if (behind != 0) {
		const std::array<uint32_t, 3> mode {(3u << 16u) | 16u, main, 9u};
		spirv.insert(spirv.begin() + static_cast<std::ptrdiff_t>(behind), mode.begin(), mode.end());
	}
}

static TranslateResult TranslateProgramChecked(std::span<const uint32_t> code,
                                               const CompileOptions&     options) {
	if (code.empty()) {
		EXIT("shader recompiler input is empty\n");
	}
	if (options.stage != ShaderType::Compute && options.stage != ShaderType::Vertex &&
	    options.stage != ShaderType::Pixel && options.stage != ShaderType::Mesh &&
	    options.stage != ShaderType::Local && options.stage != ShaderType::TessellationControl &&
	    options.stage != ShaderType::TessellationEvaluation) {
		EXIT("shader recompiler received unsupported stage %u\n",
		     static_cast<unsigned>(options.stage));
	}

	const auto compile_begin = std::chrono::steady_clock::now();
	const auto phase_ms      = [&compile_begin]() {
		return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		                                 std::chrono::steady_clock::now() - compile_begin)
		                                 .count());
	};

	LOGF("%s phase begin: stage=%s hash=0x%016" PRIx64 " code_words=%" PRIu64 " decode\n",
	     GetDumpLabel(options), StageName(options.stage), options.shader_hash,
	     static_cast<uint64_t>(code.size()));

	// KYTY_PRECOMPILE_FAST=1: reuse decoded RDNA2 + native/structured CFG across permutations
	// sharing the exact same guest code bytes (skips ~204 duplicate decode+CFG runs at boot).
	struct CachedFrontend {
		Decoder::Program decoded;
		CFG::Graph       native_cfg;
		CFG::Graph       structured_cfg;
		bool             use_structured = false;
	};
	static const bool fast_frontend_cache = [] {
		const char* v = KYTY_GETENV("KYTY_PRECOMPILE_FAST");
		return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0;
	}();
	static std::shared_mutex                                           g_fe_mutex;
	static std::unordered_map<uint64_t, std::shared_ptr<CachedFrontend>> g_fe_cache;
	const uint64_t fe_key = [&] {
		uint64_t h = XXH3_64bits(code.data(), code.size() * sizeof(uint32_t));
		if (!options.back_code.empty()) {
			h ^= XXH3_64bits(options.back_code.data(), options.back_code.size() * sizeof(uint32_t)) *
			     0x9E3779B97F4A7C15ull;
		}
		if (options.stage == ShaderType::Local) h ^= 0x517CC1B727220A95ull;
		return h;
	}();

	std::shared_ptr<CachedFrontend> fe;
	if (fast_frontend_cache && !options.dump_ir) {
		std::shared_lock lock(g_fe_mutex);
		if (const auto it = g_fe_cache.find(fe_key); it != g_fe_cache.end()) {
			fe = it->second;
		}
	}
	std::string decoded_dump;
	if (!fe) {
		fe = std::make_shared<CachedFrontend>();
		std::vector<uint32_t> joined_code;
		if (!options.back_code.empty()) {
			fe->decoded = DecodeFusedProgram(code, options.back_code, joined_code);
		} else if (options.stage == ShaderType::Local) {
			fe->decoded = Decoder::DecodeFrontProgram(code);
			// The separately compiled hull half runs in the next Vulkan stage.
			auto& handoff     = fe->decoded.instructions.back();
			handoff.opcode    = Decoder::Opcode::S_ENDPGM;
			handoff.src_count = 0;
		} else {
			Decoder::DecodeProgram(code, fe->decoded);
		}
		LOGF("%s phase end: stage=%s hash=0x%016" PRIx64 " decode instructions=%" PRIu64
		     " elapsed_ms=%" PRIu64 "\n",
		     GetDumpLabel(options), StageName(options.stage), options.shader_hash,
		     static_cast<uint64_t>(fe->decoded.instructions.size()), phase_ms());

		// KYTY_DEBUG_DUMP_SPIRV also writes the decoded RDNA2 code to rdna_<hash>.txt (precompiled
		// shaders included, which translate without dumps).
		if (DumpRequested(options.shader_hash)) [[unlikely]] {
			const auto text = Decoder::ProgramToString(fe->decoded);
			const auto name = fmt::format("rdna_{:016x}.txt", options.shader_hash);
			if (auto* file = std::fopen(name.c_str(), "wb"); file != nullptr) {
				std::fwrite(text.data(), 1, text.size(), file);
				std::fclose(file);
			}
		}
		if (options.dump_ir) {
			decoded_dump = Decoder::ProgramToString(fe->decoded);
			if (options.early_dump) {
				// The hash, since shaders translate on several threads and their dumps interleave.
				LOGF("%s decoded RDNA2 (early) hash=0x%016" PRIx64 ":\n%s", GetDumpLabel(options),
				     options.shader_hash, decoded_dump.c_str());
			}
		}

		LOGF("%s phase begin: stage=%s hash=0x%016" PRIx64 " CFG BuildGraph\n", GetDumpLabel(options),
		     StageName(options.stage), options.shader_hash);
		fe->native_cfg = CFG::BuildGraph(fe->decoded);
		LOGF("%s phase end: stage=%s hash=0x%016" PRIx64 " CFG BuildGraph blocks=%" PRIu64
		     " loops=%" PRIu64 " back_edges=%" PRIu64 " elapsed_ms=%" PRIu64 "\n",
		     GetDumpLabel(options), StageName(options.stage), options.shader_hash,
		     static_cast<uint64_t>(fe->native_cfg.blocks.size()),
		     static_cast<uint64_t>(fe->native_cfg.natural_loops.size()),
		     static_cast<uint64_t>(fe->native_cfg.back_edges.size()), phase_ms());
		if (fe->native_cfg.irreducible) {
			LogDispatcherFallback(options, fe->native_cfg, "build");
		} else {
			LOGF("%s phase begin: stage=%s hash=0x%016" PRIx64 " CFG Structurize\n",
			     GetDumpLabel(options), StageName(options.stage), options.shader_hash);
			fe->structured_cfg = CFG::Structurize(fe->native_cfg);
			if (fe->structured_cfg.unsupported) {
				fe->native_cfg.unsupported        = true;
				fe->native_cfg.failure_kind       = fe->structured_cfg.failure_kind;
				fe->native_cfg.failure_block      = fe->structured_cfg.failure_block;
				fe->native_cfg.unsupported_reason = fe->structured_cfg.unsupported_reason;
				LogDispatcherFallback(options, fe->native_cfg, "structurize");
			} else {
				fe->use_structured = true;
				LOGF("%s structured CFG success: blocks=%" PRIu64 "\n", GetDumpLabel(options),
				     static_cast<uint64_t>(fe->structured_cfg.blocks.size()));
			}
			const auto& sel = fe->use_structured ? fe->structured_cfg : fe->native_cfg;
			LOGF("%s phase end: stage=%s hash=0x%016" PRIx64 " CFG Structurize blocks=%" PRIu64
			     " loops=%" PRIu64 " elapsed_ms=%" PRIu64 "\n",
			     GetDumpLabel(options), StageName(options.stage), options.shader_hash,
			     static_cast<uint64_t>(sel.blocks.size()),
			     static_cast<uint64_t>(sel.natural_loops.size()), phase_ms());
		}
		if (fast_frontend_cache && !options.dump_ir) {
			std::unique_lock lock(g_fe_mutex);
			if (g_fe_cache.size() < 4096u) {
				g_fe_cache.try_emplace(fe_key, fe);
			}
		}
	}

	const auto& decoded    = fe->decoded;
	const auto& native_cfg = fe->native_cfg;
	const auto& cfg        = fe->use_structured ? fe->structured_cfg : fe->native_cfg;
	Frontend::EmbeddedFetchPlan embedded_fetch;
	if ((options.stage == ShaderType::Vertex || options.stage == ShaderType::Local) &&
	    options.input_info.vertex != nullptr && options.input_info.vertex->fetch_embedded) {
		embedded_fetch = DetectEmbeddedVertexFetch(
		    decoded, options.input_info.vertex, options.user_data_base,
		    static_cast<uint32_t>(options.user_data.size()), options.wave_size);
		if (!embedded_fetch.loads.empty()) {
			LOGF("%s embedded vertex fetch plan: detected=%" PRIu64 "\n", GetDumpLabel(options),
			     static_cast<uint64_t>(embedded_fetch.loads.size()));
		}
	}
	Frontend::TranslateOptions translate_options {
	    .stage            = options.stage,
	    .wave_size        = options.wave_size,
	    .shader_hash      = options.shader_hash,
	    .user_data_base   = options.user_data_base,
	    .user_data_count  = static_cast<uint32_t>(options.user_data.size()),
	    .input_info       = options.input_info,
	    .embedded_fetch   = embedded_fetch.loads.empty() ? nullptr : &embedded_fetch,
	};
	LOGF("%s phase begin: stage=%s hash=0x%016" PRIx64 " IR TranslateProgram\n",
	     GetDumpLabel(options), StageName(options.stage), options.shader_hash);
	auto ir = Frontend::TranslateProgram(decoded, cfg, translate_options);
	LOGF("%s phase end: stage=%s hash=0x%016" PRIx64 " IR TranslateProgram blocks=%" PRIu64
	     " elapsed_ms=%" PRIu64 "\n",
	     GetDumpLabel(options), StageName(options.stage), options.shader_hash,
	     static_cast<uint64_t>(ir.blocks.size()), phase_ms());
	IR::RewriteToSsa(ir.blocks);
	IR::ConstantPropagationPass(ir.blocks, ir.wave_size);
	IR::ResolveControlFlowIdentities(ir);
	IR::RemoveIdentities(ir.blocks);
	IR::EliminateDeadCode(ir.blocks);
	const auto read_lane_stats = IR::EliminateReadLane(ir, ir.wave_size);
	if (read_lane_stats.rewritten_reads != 0) {
		LOGF("%s read-lane elimination: reads=%" PRIu32 "\n", GetDumpLabel(options),
		     read_lane_stats.rewritten_reads);
		IR::ConstantPropagationPass(ir.blocks, ir.wave_size);
		IR::ResolveControlFlowIdentities(ir);
		IR::RemoveIdentities(ir.blocks);
		IR::EliminateDeadCode(ir.blocks);
	}
	// After read-lane elimination, so the reads it turns lane-local no longer stop a chain.
	if (ExecSelectSinkingEnabled()) {
		const auto sinking = IR::SinkExecSelects(ir.blocks, ir.stage == ShaderType::Compute);
		if (sinking.sunk != 0) {
			LOGF("%s exec select sinking: selects=%" PRIu32 " sunk=%" PRIu32 "\n",
			     GetDumpLabel(options), sinking.selects, sinking.sunk);
			IR::RemoveIdentities(ir.blocks);
			IR::EliminateDeadCode(ir.blocks);
		}
	}
	LowerTessellationMemory(ir, options);
	std::string cfg_dump;
	if (options.dump_ir) {
		cfg_dump = CFG::GraphToString(cfg);
		if (options.early_dump) {
			LOGF("%s native IR before resource tracking:\n%s", GetDumpLabel(options),
			     MakeIrDump(cfg_dump, ir).c_str());
		}
	}
	ir.bindless_images = options.bindless_images;
	try {
		IR::TrackResources(ir, decoded, native_cfg);
	} catch (const IR::ResourceTrackingError& error) {
		Log::WriteToConsoleAndLog(
		    fmt::format("Warning: skipping shader with unsupported resources: {}\n", error.what()));
		return {.skip_dispatch = true};
	}
	// The plan is extracted from these values next: a plan value this DCE frees is left as Void in
	// the plan (the title cs 47e9336d / a8faef16 was skipped for that). Required here only; the
	// KYTY_DCE_PLAN_ROOTS gate stays for the call inside resource tracking (see PlanRoots).
	const auto plan_roots = IR::PlanRoots(ir, true);
	static const bool verify_plan_roots = KYTY_GETENV("KYTY_VERIFY_PLAN_ROOTS") != nullptr;
	if (verify_plan_roots) {
		// Roots DCE would drop without the fix (its seed rule; a chain dropped only through
		// another dead instruction is not counted).
		uint32_t removed = 0;
		for (const auto& root: plan_roots) {
			const auto* inst = root.Resolve().TryInstruction();
			if (inst != nullptr && inst->Parent() != nullptr && !inst->MayHaveSideEffects() &&
			    std::ranges::none_of(inst->Uses(), [](const IR::Use& use) {
				    return use.user->Parent() == nullptr;
			    })) {
				removed++;
			}
		}
		LOGF("%s plan-roots: hash=0x%016" PRIx64 " roots=%" PRIu64 " dead=%" PRIu32 "\n",
		     GetDumpLabel(options), options.shader_hash, static_cast<uint64_t>(plan_roots.size()),
		     removed);
	}
	IR::EliminateDeadCode(ir.blocks, plan_roots);
	TranslateResult result;
	result.program = std::move(ir);
	if (options.dump_ir) {
		result.decoded_dump = std::move(decoded_dump);
		result.cfg_dump     = std::move(cfg_dump);
	}
	return result;
}

TranslateResult TranslateProgram(std::span<const uint32_t> code, const CompileOptions& options) {
	try {
		return TranslateProgramChecked(code, options);
	} catch (const Decoder::DecodeError& error) {
		const auto word = error.pc / 4u;
		Log::WriteToConsoleAndLog(fmt::format(
		    "Warning: skipping shader 0x{:016x}: {} raw=[0x{:08x} 0x{:08x} 0x{:08x}]\n",
		    options.shader_hash, error.what(), word < code.size() ? code[word] : 0u,
		    word + 1u < code.size() ? code[word + 1u] : 0u,
		    word + 2u < code.size() ? code[word + 2u] : 0u));
		return {.skip_dispatch = true};
	} catch (const CFG::BuildError& error) {
		Log::WriteToConsoleAndLog(fmt::format("Warning: skipping shader 0x{:016x}: {}\n",
		                                      options.shader_hash, error.what()));
		return {.skip_dispatch = true};
	}
}

CompileResult CompileProgram(TranslateResult translated, const CompileOptions& options,
                             const IR::ResourceSpecialization& specialization,
                             uint32_t push_data_start_dword) {
	const auto emit_begin = std::chrono::steady_clock::now();
	auto& ir = translated.program;
	// Replays of older records (baked strides and formats) build the module a dispatch builds now.
	auto normalized = specialization;
	IR::NormalizeBufferSpecialization(normalized, ir.stage, ir.info, IR::ShaderDataBaseDwords(ir));
	IR::ApplyResourceSpecialization(ir, normalized);
	// The resource plan owns host descriptor evaluation now. Keep only dependencies consumed
	// by GPU memory operations; bound descriptor dwords must not retain shader instructions.
	for (auto& inst: ir.value_storage) {
		inst.Invalidate();
	}
	for (auto* block: ir.blocks) {
		for (auto& inst: *block) {
			const auto op = inst.GetOpcode();
			uint32_t first = 0;
			if (op == IR::ValueOpcode::GetBufferResource) {
				if (std::ranges::any_of(inst.Uses(), [&](const IR::Use& use) {
					return ir.memory_info[use.user->Flags<IR::MemoryFlags>().index].kind ==
					       IR::ResourceKind::IndirectBuffer;
				})) {
					continue;
				}
				const auto resource = inst.Flags<uint32_t>();
				first               = resource < ir.info.buffers.size() &&
				                              ir.info.buffers[resource].indirect_root == resource
				                          ? 1u
				                          : 0u;
			} else if (op == IR::ValueOpcode::GetImageResource) {
				const auto resource = inst.Flags<uint32_t>();
				first = resource < ir.info.images.size() &&
				                ir.info.images[resource].indirect_root == resource ? 1u : 0u;
			} else if (op != IR::ValueOpcode::GetSamplerResource) {
				continue;
			}
			for (size_t index = first; index < inst.NumArgs(); index++) {
				inst.SetArg(index, IR::Value(0u));
			}
		}
	}
	ir.value_storage.clear();
	if (PostSpecConstPropEnabled()) {
		IR::ConstantPropagationPass(ir.blocks, ir.wave_size);
		IR::ResolveControlFlowIdentities(ir);
	}
	IR::RemoveIdentities(ir.blocks);
	IR::EliminateDeadCode(ir.blocks);
	// KYTY_DEBUG_NO_MASKED_SELECTS=1 keeps them (A/B runs).
	static const bool masked_selects = KYTY_GETENV("KYTY_DEBUG_NO_MASKED_SELECTS") == nullptr;
	if (const auto selects = masked_selects ? IR::EliminateMaskedSelects(ir.blocks) : 0u;
	    selects != 0) {
		LOGF("%s masked select elimination: selects=%" PRIu32 "\n", GetDumpLabel(options), selects);
		IR::RemoveIdentities(ir.blocks);
		IR::EliminateDeadCode(ir.blocks);
	}

	IR::CollectShaderInfo(ir, options.input_info);
	IR::AllocateBindings(ir, push_data_start_dword,
	                     ir.stage == ShaderType::Compute && options.input_info.compute != nullptr &&
	                         options.input_info.compute->lds_storage,
	                     TableMode());
	std::string ir_dump;
	if (options.dump_ir) {
		ir_dump = MakeIrDump(translated.cfg_dump, ir);
		if (options.early_dump) {
			LOGF("%s native IR and bindings (early):\n%s", GetDumpLabel(options), ir_dump.c_str());
		}
	}

	LOGF("%s phase begin: stage=%s hash=0x%016" PRIx64 " SPIR-V EmitProgram\n",
	     GetDumpLabel(options), StageName(ir.stage), ir.shader_hash);
	auto spirv = Spirv::EmitProgram(ir, options.input_info);
	LOGF("%s phase end: stage=%s hash=0x%016" PRIx64 " SPIR-V EmitProgram words=%" PRIu64
	     " elapsed_ms=%" PRIu64 "\n",
	     GetDumpLabel(options), StageName(ir.stage), ir.shader_hash,
	     static_cast<uint64_t>(spirv.size()),
	     static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
	                               std::chrono::steady_clock::now() - emit_begin)
	                               .count()));
	const bool replaced = ApplyShaderReplacement(ir, options.input_info, spirv);
	if (!replaced) {
		const Spirv::EmitOptions emit_options {.relaxed_float = RelaxedFloat(ir.shader_hash, ir.stage),
		                                       .amd_host      = AmdHost()};
		if (emit_options.relaxed_float || emit_options.amd_host) {
			// Only now: the lookup above goes by the exact translation.
			spirv = Spirv::EmitProgram(ir, options.input_info, emit_options);
		}
		RunLightweightSpirvOpt(spirv, GetSpirvOptMode());
		if (PackedCoordFixWanted(ir.shader_hash, ir.stage)) {
			if (const uint32_t changed = Spirv::UnpackPackedImageCoords(spirv); changed != 0u) {
				Log::WriteToConsoleAndLog(fmt::format(
				    "coord-fix: {:016x} picture coordinates rebuilt in {} image instruction(s)\n", ir.shader_hash, changed));
			}
		}
	}
	if (ir.stage == ShaderType::Pixel && options.input_info.pixel != nullptr &&
	    options.input_info.pixel->ps_early_z_forced) {
		ForceEarlyFragmentTests(spirv);
	}
	// LocalSize of the module that will run (a replacement may change it); see shaders.cpp.
	for (size_t word = 5; word < spirv.size();) {
		const uint32_t count  = spirv[word] >> 16u;
		const uint32_t opcode = spirv[word] & 0xffffu;
		if (count == 0u || opcode == 54u /* OpFunction */) break;
		if (opcode == 16u /* OpExecutionMode */ && count >= 6u && word + 5u < spirv.size() &&
		    spirv[word + 2u] == 17u /* LocalSize */) {
			ir.local_invocations = spirv[word + 3u] * spirv[word + 4u] * spirv[word + 5u];
			break;
		}
		word += count;
	}
	// KYTY_DEBUG_DUMP_SPIRV: writes the module to spv_<hash>.spv.
	if (DumpRequested(ir.shader_hash)) {
		const auto name = fmt::format("spv_{:016x}.spv", ir.shader_hash);
		if (auto* file = std::fopen(name.c_str(), "wb"); file != nullptr) {
			std::fwrite(spirv.data(), sizeof(uint32_t), spirv.size(), file);
			std::fclose(file);
		}
	}
	CompileResult result;
	result.spirv   = std::move(spirv);
	result.program = std::move(ir);
	if (options.dump_ir) {
		result.decoded_dump = std::move(translated.decoded_dump);
		result.ir_dump      = std::move(ir_dump);
	}
	return result;
}

} // namespace Libs::Graphics::ShaderRecompiler
