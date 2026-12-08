# rt-01 proposed emitter diffs (verbatim from the external AI)

(1) KYTY_BVH8_WIDE_LOAD — spirvEmitterTrinityBvh.cpp
```
--- a/src/spirvEmitterTrinityBvh.cpp
+++ b/src/spirvEmitterTrinityBvh.cpp
@@ -63,6 +63,27 @@ struct Bvh8Emitter {
 		const auto id = s.builder.AllocateId();
 		s.builder.AddFunction(spv::OpLoad, u, id, pointer, spv::MemoryAccessAlignedMask, 4u);
 		return id;
 	}
+	std::array<uint32_t, 16> Block64(uint32_t block) {
+		const auto ptr_v4 = s.builder.Type(spv::OpTypePointer, spv::StorageClassPhysicalStorageBuffer, v4);
+		std::array<uint32_t, 16> words;
+		for (uint32_t q = 0; q < 4; ++q) {
+			const auto address = q == 0 ? block
+			    : Binary(s, spv::OpIAdd, w, block, ConstantDeviceAddress(s, uint64_t{q} * 16));
+			const auto pointer = Unary(s, spv::OpConvertUToPtr, ptr_v4, address);
+			const auto vec = s.builder.AllocateId();
+			s.builder.AddFunction(spv::OpLoad, v4, vec, pointer, spv::MemoryAccessAlignedMask, 16u);
+			for (uint32_t i = 0; i < 4; ++i) words[q * 4 + i] = Extract(u, vec, i);
+		}
+		return words;
+	}
+	uint32_t BitsConst(const std::array<uint32_t, 16>& words, uint32_t bit_offset, uint32_t width) {
+		const uint32_t wi = bit_offset >> 5, sh = bit_offset & 31u;
+		uint32_t val = sh == 0 ? words[wi] : Shr(words[wi], sh);
+		if (sh + width > 32u) {
+			val = Or(val, Shl(words[wi + 1], 32u - sh));
+		}
+		return And(val, C((1u << width) - 1u));
+	}
 	uint32_t Call(uint32_t type, uint32_t function, std::span<const uint32_t> args) {
@@ -106,7 +127,10 @@ struct Bvh8Emitter {
 		const auto block = a[0], slot = a[1], flags = a[2], descriptor = a[3];
 		const auto origin = Unpack3(a[4]), direction = Unpack3(a[5]);
-		const auto flag_word = Word(block, C(15));
+		static const bool wide_load = KYTY_GETENV("KYTY_BVH8_WIDE_LOAD") != nullptr;
+		std::array<uint32_t, 16> bw {};
+		if (wide_load) bw = Block64(block);
+		const auto flag_word = wide_load ? bw[15] : Word(block, C(15));
 		const auto remap = Binary(s, spv::OpShiftRightLogical, u, flag_word, Shl(slot, 3));
@@ -119,8 +143,19 @@ struct Bvh8Emitter {
 			for (uint32_t vertex = 0; vertex < 3; ++vertex)
 				for (uint32_t axis = 0; axis < 3; ++axis)
-					positions[vertex][axis] = Float(Word(block,
-					    Add(Binary(s, spv::OpIMul, u, vertices[vertex], C(3)), C(axis))));
+					if (wide_load) {
+						const auto idx = Add(Binary(s, spv::OpIMul, u, vertices[vertex], C(3)), C(axis));
+						uint32_t wv = bw[0];
+						for (uint32_t k = 1; k < 12; ++k) wv = Choose(Eq(idx, C(k)), bw[k], wv);
+						positions[vertex][axis] = Float(wv);
+					} else {
+						positions[vertex][axis] = Float(Word(block,
+						    Add(Binary(s, spv::OpIMul, u, vertices[vertex], C(3)), C(axis))));
+					}
 			return EmitBvhTriangle(s, positions, origin, direction, remap, Add(flag_word, slot), bary);
@@ -149,7 +184,10 @@ struct Bvh8Emitter {
 	uint32_t Instance(uint32_t block, uint32_t flags, uint32_t mask, Vec3 org, Vec3 dir) {
-		const auto lo = Word(block, C(12)), hi = Word(block, C(13));
+		static const bool wide_load = KYTY_GETENV("KYTY_BVH8_WIDE_LOAD") != nullptr;
+		std::array<uint32_t, 16> bw {};
+		if (wide_load) bw = Block64(block);
+		const auto lo = wide_load ? bw[12] : Word(block, C(12));
+		const auto hi = wide_load ? bw[13] : Word(block, C(13));
@@ -156,17 +194,17 @@ struct Bvh8Emitter {
-		const auto user = Word(block, C(15));
+		const auto user = wide_load ? bw[15] : Word(block, C(15));
 		std::array<uint32_t, 10> dst;
 		dst.fill(C(~0u));
 		dst[2] = lo;
 		dst[3] = Or(And(hi, C(0x3fffff)), Shl(merged, 22));
 		dst[6] = And(user, C(0xffffff));
-		dst[7] = Choose(Eq(And(mask, Shr(user, 24)), C(0)), C(~0u), Word(block, C(14)));
+		dst[7] = Choose(Eq(And(mask, Shr(user, 24)), C(0)), C(~0u), wide_load ? bw[14] : Word(block, C(14)));
 		Vec3 transformed_org, transformed_dir;
 		for (uint32_t axis = 0; axis < 3; ++axis) {
 			Vec3 row;
-			for (uint32_t i = 0; i < 3; ++i) row[i] = Float(Word(block, C(axis * 4 + i)));
+			for (uint32_t i = 0; i < 3; ++i) row[i] = Float(wide_load ? bw[axis * 4 + i] : Word(block, C(axis * 4 + i)));
 			const auto dot = [&](const Vec3& value) {
 				return Fop(spv::OpFAdd, Fop(spv::OpFAdd, Fop(spv::OpFMul, row[0], value[0]),
 				    Fop(spv::OpFMul, row[1], value[1])), Fop(spv::OpFMul, row[2], value[2]));
 			};
-			transformed_org[axis] = Fop(spv::OpFAdd, dot(org), Float(Word(block, C(axis * 4 + 3))));
+			transformed_org[axis] = Fop(spv::OpFAdd, dot(org), Float(wide_load ? bw[axis * 4 + 3] : Word(block, C(axis * 4 + 3))));
 			transformed_dir[axis] = dot(dir);
 		}
 		return Result(dst, transformed_org, transformed_dir, C(1));
```
And in DefineBoxes() (same switch):
```
@@ -211,6 +249,64 @@ void Bvh8Emitter::DefineBoxes() {
 	const auto zero = ConstantF32Value(s, 0.0f), infinity = ConstantF32(s, 0x7f800000);
 	Vec3 inverse;
 	for (uint32_t i = 0; i < 3; ++i) inverse[i] = Fop(spv::OpFDiv, ConstantF32Value(s, 1.0f), dir[i]);
+	static const bool wide_load = KYTY_GETENV("KYTY_BVH8_WIDE_LOAD") != nullptr;
+	static const bool legacy_step_fast = KYTY_GETENV("KYTY_BVH8_HP_STEP_LEGACY") != nullptr;
+	if (wide_load) {
+		const auto fast_res = EmitValueOrDefaultIfCondition(s, compressed, result_type,
+		    Make(result_type, std::array{Make4(C(~0u), C(~0u), C(~0u), C(~0u)),
+		        Make4(C(0x7f800000), C(0x7f800000), C(0x7f800000), C(0x7f800000))}), [&] {
+			const auto bw = Block64(first);
+			uint32_t prefix = And(bw[0], C(0x1fffffff));
+			const std::array exponents {Shr(bw[1], 24), And(bw[2], C(255)), And(Shr(bw[2], 8), C(255))};
+			const auto heuristic = And(Shr(descriptor, 21), C(3));
+			const auto grow_ulp = And(Shr(descriptor, 23), C(255));
+			std::array<uint32_t, 4> out_nodes, out_keys;
+			for (uint32_t c = 0; c < 4; ++c) {
+				const auto kind = BitsConst(bw, 29u + c * 3u, 3u);
+				const auto node = Or(Shl(prefix, 3), kind);
+				const auto child_flags = BitsConst(bw, 41u + c * 4u, c == 3 ? 3u : 4u);
+				const auto step = legacy_step_fast
+				    ? Choose(Eq(kind, C(2)), C(4),
+				          Choose(Either(Either(Eq(kind, C(3)), Eq(kind, C(5))), Eq(kind, C(6))), C(2), C(1)))
+				    : Choose(Either(Eq(kind, C(3)), Eq(kind, C(6))), C(2), C(1));
+				prefix = Add(prefix, step);
+				const auto hp_invalid = legacy_step_fast ? ConstantBool(s, false) : Eq(kind, C(2));
+				const auto opaque = Both(Either(Bit(child_flags, 0), Bit(flags, 0)), Not(Bit(flags, 1)));
+				const auto nonopaque = Both(Either(Bit(child_flags, 1), Bit(flags, 1)), Not(Bit(flags, 0)));
+				const auto culled = Either(Either(Both(opaque, Bit(flags, 6)), Both(nonopaque, Bit(flags, 7))),
+				    Either(Both(Bit(child_flags, 2), Bit(flags, 8)), Both(Bit(child_flags, 3), Bit(flags, 9))));
+				const auto active = Both(Not(hp_invalid), Both(Not(Eq(And(child_flags, C(3)), C(3))), Not(culled)));
+				const auto pair_t = s.builder.Type(spv::OpTypeStruct, u, u);
+				const auto miss_p = Make(pair_t, std::array{C(~0u), C(0x7f800000)});
+				const auto hit_p = EmitValueOrDefaultIfCondition(s, active, pair_t, miss_p, [&] {
+					std::array<uint32_t, 6> bnd;
+					for (uint32_t comp = 0; comp < 6; ++comp) {
+						bnd[comp] = Call(f, decompress_function,
+						    std::array{exponents[comp % 3], BitsConst(bw, 80u + c * 108u + comp * 18u, 18u),
+						               ConstantBool(s, comp < 3)});
+					}
+					Vec3 near, far;
+					auto ok = ConstantBool(s, true);
+					for (uint32_t axis = 0; axis < 3; ++axis) {
+						ok = Both(ok, Fcmp(spv::OpFOrdLessThanEqual, bnd[axis], bnd[axis + 3]));
+						const auto lo = Fop(spv::OpFMul, Fop(spv::OpFSub, bnd[axis], org[axis]), inverse[axis]);
+						const auto hi = Fop(spv::OpFMul, Fop(spv::OpFSub, bnd[axis + 3], org[axis]), inverse[axis]);
+						const auto fwd = Fcmp(spv::OpFOrdGreaterThanEqual, inverse[axis], zero);
+						near[axis] = Select(s, f, fwd, lo, hi);
+						far[axis]  = Select(s, f, fwd, hi, lo);
+					}
+					const auto entry = Max(Max(near[0], near[1]), near[2]);
+					const auto exit  = Min(Min(far[0], far[1]), far[2]);
+					const auto exit_bits = Raw(Select(s, f, Fcmp(spv::OpFOrdEqual, exit, zero), zero, exit));
+					const auto grown = Float(EmitGlsl<GLSLstd450UMin, IR::Type::U32>(s, Add(exit_bits, grow_ulp), C(0x7f800000)));
+					ok = Both(ok, Both(Fcmp(spv::OpFOrdGreaterThanEqual, exit, zero),
+					    Both(Fcmp(spv::OpFOrdLessThan, entry, extent), Fcmp(spv::OpFOrdLessThanEqual, entry, grown))));
+					auto key = Max(entry, zero);
+					key = Select(s, f, Eq(heuristic, C(1)), Unary(s, spv::OpFNegate, f, Fop(spv::OpFSub, exit, entry)), key);
+					key = Select(s, f, Eq(heuristic, C(2)), Fop(spv::OpFAdd, entry, exit), key);
+					return Make(pair_t, std::array{Choose(ok, node, C(~0u)), Raw(Select(s, f, ok, key, infinity))});
+				});
+				out_nodes[c] = Extract(u, hit_p, 0);
+				out_keys[c]  = Extract(u, hit_p, 1);
+			}
+			return Make(result_type, std::array{Make(v4, out_nodes), Make(v4, out_keys)});
+		});
+		// Return immediately when compressed; fall through to legacy loop for uncompressed full/fp16 boxes.
+		const auto ret_lbl = s.builder.AllocateId(), fall_lbl = s.builder.AllocateId();
+		s.builder.AddFunction(spv::OpSelectionMerge, fall_lbl, spv::SelectionControlMaskNone);
+		s.builder.AddFunction(spv::OpBranchConditional, compressed, ret_lbl, fall_lbl);
+		EmitLabel(s, ret_lbl);
+		s.builder.AddFunction(spv::OpReturnValue, fast_res);
+		EmitLabel(s, fall_lbl);
+	}
```
(2) KYTY_BVH8_FAST_SORT — skip 19-step sort when <=1 child hit (claimed bit-exact because the stack ignores 0xffffffff slots):
```
@@ -186,7 +186,9 @@ void Bvh8Emitter::DefineDecompress() {
 	const auto exponent = a[0], packed = a[1], minimum = a[2];
 	const auto negative = Bit(packed, 17), mantissa = And(packed, C(0x1ffff));
-	const auto outward = Eq(Choose(negative, C(1), C(0)), Choose(minimum, C(1), C(0)));
+	static const bool fast_sort = KYTY_GETENV("KYTY_BVH8_FAST_SORT") != nullptr;
+	const auto outward = fast_sort ? Binary(s, spv::OpLogicalEqual, b, negative, minimum)
+	    : Eq(Choose(negative, C(1), C(0)), Choose(minimum, C(1), C(0)));
@@ -439,9 +441,17 @@ void Bvh8Emitter::DefineIntersect() {
 			const auto sort = Bit(d[1], 31), wide = Both(sort, Bit(d[3], 21)), tri_first = Bit(d[1], 20);
+			static const bool fast_sort = KYTY_GETENV("KYTY_BVH8_FAST_SORT") != nullptr;
+			uint32_t need_sort = sort;
+			if (fast_sort) {
+				uint32_t hit_mask = C(0);
+				for (uint32_t i = 0; i < 8; ++i)
+					hit_mask = Or(hit_mask, Choose(Not(Eq(dst[i], C(~0u))), C(1u << i), C(0)));
+				const auto multi_hit = Not(Eq(And(hit_mask, Sub(hit_mask, C(1))), C(0)));
+				need_sort = Both(sort, multi_hit);
+			}
 			constexpr std::array<std::pair<uint32_t, uint32_t>, 19> network {{{0,1}, {2,3}, {0,2}, {1,3}, {1,2},
 			    {4,5}, {6,7}, {4,6}, {5,7}, {5,6}, {0,4}, {1,5}, {1,4}, {2,6}, {3,7}, {3,6}, {2,4}, {3,5}, {3,4}}};
 			const auto unsorted = Make(slot_type, std::array{Make(v4, std::span(dst).first(4)),
 			    Make(v4, std::span(dst).subspan(4, 4))});
-			const auto sorted_result = EmitValueOrDefaultIfCondition(s, sort, slot_type, unsorted, [&] {
+			const auto sorted_result = EmitValueOrDefaultIfCondition(s, need_sort, slot_type, unsorted, [&] {
```
NOTE for (2): check whether skipping the sort when exactly one child hits is truly equivalent — the sort network may also move the single hit to slot 0 (compaction); if the stack/consumer depends on position, it is NOT bit-exact. Say which.

(3) KYTY_BVH8_FAST_STACK — spirvEmitterTrinity.cpp, inside DefineBvhStack after initial_valid:
```
+#include "common/switches.h"
...
+	static const bool fast_stack = KYTY_GETENV("KYTY_BVH8_FAST_STACK") != nullptr;
+	if (fast_stack) {
+		uint32_t ctrl = args[0], valid = initial_valid;
+		uint32_t skip_low = ConstantBool(s, false), skip_high = ConstantBool(s, false);
+		uint32_t has_top = ConstantBool(s, false), top_node = ConstantU32(s, 0xffffffff);
+		for (int i = 7; i >= 0; --i) {
+			const bool high_c = (i >= 4);
+			const auto node = s.builder.AllocateId();
+			s.builder.AddFunction(spv::OpCompositeExtract, u, node, high_c ? args[3] : args[2],
+			                      static_cast<uint32_t>(i & 3));
+			const auto sentinel = Binary(s, spv::OpIEqual, b, Bits(s, node, 3, 29), ConstantU32(s, 0x1fffffff));
+			const auto enabled = Unary(s, spv::OpLogicalNot, b, high_c ? skip_high : skip_low);
+			const auto marker = Binary(s, spv::OpLogicalAnd, b, sentinel, enabled);
+			skip_low = Binary(s, spv::OpLogicalOr, b, skip_low,
+			    Binary(s, spv::OpLogicalAnd, b, marker, Binary(s, spv::OpIEqual, b, Bits(s, node, 1, 1), zero)));
+			if (high_c) {
+				skip_high = Binary(s, spv::OpLogicalOr, b, skip_high,
+				    Binary(s, spv::OpLogicalAnd, b, marker, Binary(s, spv::OpIEqual, b, Bits(s, node, 2, 1), zero)));
+			}
+			const auto stop = Binary(s, spv::OpLogicalAnd, b, walkback, Binary(s, spv::OpIEqual, b, node, last));
+			valid = Binary(s, spv::OpLogicalAnd, b, valid, Unary(s, spv::OpLogicalNot, b, stop));
+			const auto push = Binary(s, spv::OpLogicalAnd, b, valid,
+			    Unary(s, spv::OpLogicalNot, b, Binary(s, spv::OpLogicalOr, b, sentinel, high_c ? skip_high : skip_low)));
+			const auto spill = Binary(s, spv::OpLogicalAnd, b, push, has_top);
+			ctrl = EmitValueOrDefaultIfCondition(s, spill, u, ctrl, [&] {
+				return StackPush(s, memory, ctrl, top_node, capacity);
+			});
+			top_node = Select(s, u, push, node, top_node);
+			has_top  = Binary(s, spv::OpLogicalOr, b, has_top, push);
+		}
+		const auto ret = EmitValueOrDefaultIfCondition(s, has_top, pair,
+		    EmitValueOrDefaultIfCondition(s, Unary(s, spv::OpLogicalNot, b, has_top), pair,
+		        Pair(s, ctrl, top_node), [&] { return StackPop(s, memory, ctrl, capacity); }), [&] {
+			auto c = SetBits(s, ctrl, zero, 31, 1);
+			const auto inst = Binary(s, spv::OpIEqual, b, Bits(s, top_node, 0, 3), ConstantU32(s, 6));
+			c = EmitValueOrDefaultIfCondition(s, inst, u, c, [&] {
+				const auto nested = Binary(s, spv::OpINotEqual, b, Bits(s, c, 29, 1), zero);
+				const auto discarded = Binary(s, spv::OpBitwiseOr, u,
+				    SetBits(s, c, Bits(s, c, 5, 5), 0, 5), ConstantU32(s, 1u << 30));
+				return Binary(s, spv::OpBitwiseOr, u,
+				    SetBits(s, Select(s, u, nested, discarded, c), zero, 5, 5), ConstantU32(s, 1u << 29));
+			});
+			return Pair(s, c, top_node);
+		});
+		s.builder.AddFunction(spv::OpReturnValue, ret);
+		s.builder.AddFunction(spv::OpFunctionEnd);
+		if (local) s.lds_variable = old_lds;
+		if (buffer) s.lds_base_dwords = old_base;
+		return;
+	}
```
The external AI's own caveat for (3): for strict overflow-flag parity when count == capacity, gate has_top on count < capacity.
