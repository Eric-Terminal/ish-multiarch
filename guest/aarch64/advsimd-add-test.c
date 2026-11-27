#include <assert.h>
#include <string.h>

#include "guest/aarch64/decode.h"
#include "guest/aarch64/execute.h"

#define ADVSIMD_ADD_FIXED_MASK UINT32_C(0xbf20fc00)
#define ADVSIMD_ADD_FIXED_BITS UINT32_C(0x0e208400)
#define ADVSIMD_ADD_VARIABLE_MASK UINT32_C(0x40df03ff)
#define ADVSIMD_ADD_SCALAR_FIXED_MASK UINT32_C(0xffe0fc00)
#define ADVSIMD_ADD_SCALAR_FIXED_BITS UINT32_C(0x5ee08400)
#define ADVSIMD_ADD_SCALAR_VARIABLE_MASK UINT32_C(0x001f03ff)
#define ADVSIMD_ADD_SCALAR_FAMILY_BITS UINT32_C(0x5e208400)
#define ADVSIMD_ADDV_FIXED_MASK UINT32_C(0xbf3ffc00)
#define ADVSIMD_ADDV_FIXED_BITS UINT32_C(0x0e31b800)
#define ADVSIMD_ADDV_VARIABLE_MASK UINT32_C(0x40c003ff)
#define ADVSIMD_NEG_FIXED_MASK UINT32_C(0xbf3ffc00)
#define ADVSIMD_NEG_FIXED_BITS UINT32_C(0x2e20b800)
#define ADVSIMD_NEG_VARIABLE_MASK UINT32_C(0x40c003ff)
#define ADVSIMD_ADDP_SCALAR_FIXED_MASK UINT32_C(0xfffffc00)
#define ADVSIMD_ADDP_SCALAR_FIXED_BITS UINT32_C(0x5ef1b800)
#define ADVSIMD_ADDP_SCALAR_VARIABLE_MASK UINT32_C(0x000003ff)

static dword_t encode(bool q, byte_t size, byte_t rm, byte_t rn, byte_t rd) {
    return ADVSIMD_ADD_FIXED_BITS |
            (dword_t) q << 30 |
            (dword_t) size << 22 |
            (dword_t) rm << 16 |
            (dword_t) rn << 5 |
            rd;
}

static dword_t encode_scalar_add(byte_t rm, byte_t rn, byte_t rd) {
    return ADVSIMD_ADD_SCALAR_FIXED_BITS |
            (dword_t) rm << 16 |
            (dword_t) rn << 5 |
            rd;
}

static dword_t encode_scalar_add_family(
        byte_t size, byte_t rm, byte_t rn, byte_t rd) {
    return ADVSIMD_ADD_SCALAR_FAMILY_BITS |
            (dword_t) size << 22 |
            (dword_t) rm << 16 |
            (dword_t) rn << 5 |
            rd;
}

static dword_t encode_scalar_addp(byte_t rn, byte_t rd) {
    return ADVSIMD_ADDP_SCALAR_FIXED_BITS |
            (dword_t) rn << 5 | rd;
}

static dword_t encode_addv(bool q, byte_t size, byte_t rn, byte_t rd) {
    return ADVSIMD_ADDV_FIXED_BITS |
            (dword_t) q << 30 |
            (dword_t) size << 22 |
            (dword_t) rn << 5 |
            rd;
}

static dword_t encode_neg(bool q, byte_t size, byte_t rn, byte_t rd) {
    return ADVSIMD_NEG_FIXED_BITS |
            (dword_t) q << 30 |
            (dword_t) size << 22 |
            (dword_t) rn << 5 |
            rd;
}

static struct aarch64_decoded decode(dword_t word) {
    struct aarch64_decoded instruction = {0};
    bool decoded = aarch64_decode(word, &instruction);
    assert(decoded);
    use(decoded);
    return instruction;
}

static void execute_instruction(struct cpu_state *cpu, dword_t word) {
    struct aarch64_decoded instruction = decode(word);
    struct aarch64_execute_result result =
            aarch64_execute(cpu, NULL, &instruction);
    assert(result.stop == AARCH64_EXECUTE_RETIRED);
}

static void assert_decode(dword_t word, byte_t width, byte_t element_size,
        byte_t rd, byte_t rn, byte_t rm) {
    struct aarch64_decoded instruction = decode(word);
    assert(instruction.opcode == AARCH64_OP_ADVSIMD_ADD);
    assert(instruction.width == width);
    assert(instruction.operands.advsimd_three_same.rd == rd);
    assert(instruction.operands.advsimd_three_same.rn == rn);
    assert(instruction.operands.advsimd_three_same.rm == rm);
    assert(instruction.operands.advsimd_three_same.element_size ==
            element_size);
}

static bool is_scalar_add(const struct aarch64_decoded *instruction) {
    return instruction->opcode == AARCH64_OP_ADVSIMD_ADD &&
            instruction->width == 64 &&
            instruction->operands.advsimd_three_same.element_size == 8;
}

static bool is_vector_add(const struct aarch64_decoded *instruction) {
    return instruction->opcode == AARCH64_OP_ADVSIMD_ADD &&
            !is_scalar_add(instruction);
}

static bool is_scalar_neg(const struct aarch64_decoded *instruction) {
    return instruction->opcode == AARCH64_OP_ADVSIMD_NEG &&
            instruction->width == 64 &&
            instruction->operands.advsimd_unary.element_size == 8;
}

static bool is_vector_neg(const struct aarch64_decoded *instruction) {
    return instruction->opcode == AARCH64_OP_ADVSIMD_NEG &&
            !is_scalar_neg(instruction);
}

static void test_llvm_vectors(void) {
    assert_decode(UINT32_C(0x0e258483), 64, 1, 3, 4, 5);
    assert_decode(UINT32_C(0x4e2884e6), 128, 1, 6, 7, 8);
    assert_decode(UINT32_C(0x0e6b8549), 64, 2, 9, 10, 11);
    assert_decode(UINT32_C(0x4e6e85ac), 128, 2, 12, 13, 14);
    assert_decode(UINT32_C(0x0eb1860f), 64, 4, 15, 16, 17);
    assert_decode(UINT32_C(0x4eb48672), 128, 4, 18, 19, 20);
    assert_decode(UINT32_C(0x4ef786d5), 128, 8, 21, 22, 23);
    assert_decode(UINT32_C(0x4eff879c), 128, 8, 28, 28, 31);
}

static void test_encoding_space(void) {
    assert((ADVSIMD_ADD_FIXED_MASK & ADVSIMD_ADD_VARIABLE_MASK) == 0);
    assert((ADVSIMD_ADD_FIXED_MASK | ADVSIMD_ADD_VARIABLE_MASK) ==
            UINT32_MAX);
    unsigned decoded_count = 0;
    for (unsigned q = 0; q < 2; q++) {
        for (unsigned size = 0; size < 4; size++) {
            for (unsigned rm = 0; rm < 32; rm++) {
                for (unsigned rn = 0; rn < 32; rn++) {
                    for (unsigned rd = 0; rd < 32; rd++) {
                        struct aarch64_decoded instruction;
                        bool decoded = aarch64_decode(encode(q,
                                (byte_t) size, (byte_t) rm, (byte_t) rn,
                                (byte_t) rd), &instruction);
                        bool expected = q != 0 || size != 3;
                        assert(decoded == expected);
                        if (!decoded)
                            continue;
                        decoded_count++;
                        assert(instruction.opcode == AARCH64_OP_ADVSIMD_ADD);
                        assert(instruction.width == (q ? 128 : 64));
                        assert(instruction.operands.advsimd_three_same.rd ==
                                rd);
                        assert(instruction.operands.advsimd_three_same.rn ==
                                rn);
                        assert(instruction.operands.advsimd_three_same.rm ==
                                rm);
                        assert(instruction.operands.advsimd_three_same.
                                element_size == (1U << size));
                    }
                }
            }
        }
    }
    assert(decoded_count == 229376);
}

static void test_fixed_bits(void) {
    dword_t base = encode(true, 3, 2, 1, 0);
    for (unsigned bit = 0; bit < 32; bit++) {
        if ((ADVSIMD_ADD_FIXED_MASK & (UINT32_C(1) << bit)) == 0)
            continue;
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(base ^ (UINT32_C(1) << bit),
                &instruction);
        assert(!decoded || !is_vector_add(&instruction));
    }
}

static void test_scalar_add_decode(void) {
    assert_decode(UINT32_C(0x5ee28420), 64, 8, 0, 1, 2);
    assert_decode(UINT32_C(0x5ee58483), 64, 8, 3, 4, 5);
    assert_decode(UINT32_C(0x5eff87dd), 64, 8, 29, 30, 31);
    // GCC cc1 实际触发的 V31 目标与左源别名指令。
    assert_decode(UINT32_C(0x5efe87ff), 64, 8, 31, 31, 30);

    assert((ADVSIMD_ADD_SCALAR_FIXED_MASK &
            ADVSIMD_ADD_SCALAR_VARIABLE_MASK) == 0);
    assert((ADVSIMD_ADD_SCALAR_FIXED_MASK |
            ADVSIMD_ADD_SCALAR_VARIABLE_MASK) == UINT32_MAX);
    unsigned decoded_count = 0;
    for (unsigned rm = 0; rm < 32; rm++) {
        for (unsigned rn = 0; rn < 32; rn++) {
            for (unsigned rd = 0; rd < 32; rd++) {
                struct aarch64_decoded instruction = decode(
                        encode_scalar_add(
                                (byte_t) rm, (byte_t) rn, (byte_t) rd));
                assert(is_scalar_add(&instruction));
                assert(instruction.operands.advsimd_three_same.rd == rd);
                assert(instruction.operands.advsimd_three_same.rn == rn);
                assert(instruction.operands.advsimd_three_same.rm == rm);
                decoded_count++;
            }
        }
    }
    assert(decoded_count == 32768);

    unsigned reserved_count = 0;
    for (unsigned size = 0; size < 3; size++) {
        for (unsigned rm = 0; rm < 32; rm++) {
            for (unsigned rn = 0; rn < 32; rn++) {
                for (unsigned rd = 0; rd < 32; rd++) {
                    struct aarch64_decoded instruction;
                    bool decoded = aarch64_decode(encode_scalar_add_family(
                            (byte_t) size, (byte_t) rm, (byte_t) rn,
                            (byte_t) rd), &instruction);
                    assert(!decoded);
                    reserved_count++;
                }
            }
        }
    }
    assert(reserved_count == 98304);

    const dword_t base = encode_scalar_add(2, 1, 0);
    for (unsigned bit = 0; bit < 32; bit++) {
        if ((ADVSIMD_ADD_SCALAR_FIXED_MASK &
                (UINT32_C(1) << bit)) == 0)
            continue;
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(
                base ^ (UINT32_C(1) << bit), &instruction);
        assert(!decoded || !is_scalar_add(&instruction));
    }

    static const dword_t neighbors[] = {
        UINT32_C(0x7ee28420), // 标量 SUB。
        UINT32_C(0x5ee20c20), // 标量 SQADD。
        UINT32_C(0x7ee20c20), // 标量 UQADD。
        UINT32_C(0x7ee28c20), // 标量 CMEQ。
        UINT32_C(0x5ee09820), // 标量 CMEQ #0。
        UINT32_C(0x5ee23420), // 标量 CMGT。
        UINT32_C(0x7ee23420), // 标量 CMHI。
        UINT32_C(0x5ee28c20), // 标量 CMTST。
        UINT32_C(0x5ef1b820), // 标量 ADDP。
        UINT32_C(0x4ee28420), // 向量 ADD。
        UINT32_C(0x8b020020), // 通用寄存器 ADD。
        UINT32_C(0x1e622820), // 标量浮点 FADD。
    };
    for (unsigned index = 0;
            index < sizeof(neighbors) / sizeof(neighbors[0]); index++) {
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(neighbors[index], &instruction);
        assert(!decoded || !is_scalar_add(&instruction));
    }
}

static void assert_addv_decode(dword_t word, byte_t width,
        byte_t element_size, byte_t rd, byte_t rn) {
    struct aarch64_decoded instruction = decode(word);
    assert(instruction.opcode == AARCH64_OP_ADVSIMD_ADDV);
    assert(instruction.width == width);
    assert(instruction.operands.advsimd_across_lanes.rd == rd);
    assert(instruction.operands.advsimd_across_lanes.rn == rn);
    assert(instruction.operands.advsimd_across_lanes.element_size ==
            element_size);
}

static void test_addv_decode(void) {
    assert_addv_decode(UINT32_C(0x0e31b820), 64, 1, 0, 1);
    assert_addv_decode(UINT32_C(0x4e31b883), 128, 1, 3, 4);
    assert_addv_decode(UINT32_C(0x0e71b8c5), 64, 2, 5, 6);
    assert_addv_decode(UINT32_C(0x4e71b907), 128, 2, 7, 8);
    assert_addv_decode(UINT32_C(0x4eb1bbff), 128, 4, 31, 31);
    // GCC cc1 实际触发的 V31 自别名指令。
    assert_addv_decode(UINT32_C(0x4e71bbff), 128, 2, 31, 31);

    assert((ADVSIMD_ADDV_FIXED_MASK &
            ADVSIMD_ADDV_VARIABLE_MASK) == 0);
    assert((ADVSIMD_ADDV_FIXED_MASK |
            ADVSIMD_ADDV_VARIABLE_MASK) == UINT32_MAX);
    unsigned decoded_count = 0;
    unsigned reserved_count = 0;
    for (unsigned q = 0; q < 2; q++) {
        for (unsigned size = 0; size < 4; size++) {
            for (unsigned rn = 0; rn < 32; rn++) {
                for (unsigned rd = 0; rd < 32; rd++) {
                    struct aarch64_decoded instruction;
                    bool decoded = aarch64_decode(encode_addv(q,
                            (byte_t) size, (byte_t) rn, (byte_t) rd),
                            &instruction);
                    bool expected = size < 2 || (q != 0 && size == 2);
                    assert(decoded == expected);
                    if (!expected) {
                        reserved_count++;
                        continue;
                    }
                    decoded_count++;
                    assert(instruction.opcode == AARCH64_OP_ADVSIMD_ADDV);
                    assert(instruction.width == (q ? 128 : 64));
                    assert(instruction.operands.advsimd_across_lanes.rd ==
                            rd);
                    assert(instruction.operands.advsimd_across_lanes.rn ==
                            rn);
                    assert(instruction.operands.advsimd_across_lanes.
                            element_size == (1U << size));
                }
            }
        }
    }
    assert(decoded_count == 5120);
    assert(reserved_count == 3072);

    dword_t base = encode_addv(true, 1, 31, 31);
    for (unsigned bit = 0; bit < 32; bit++) {
        if ((ADVSIMD_ADDV_FIXED_MASK & (UINT32_C(1) << bit)) == 0)
            continue;
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(base ^ (UINT32_C(1) << bit),
                &instruction);
        assert(!decoded || instruction.opcode != AARCH64_OP_ADVSIMD_ADDV);
    }

    static const dword_t neighbors[] = {
        UINT32_C(0x0e303820), // SADDLV。
        UINT32_C(0x2e303820), // UADDLV。
        UINT32_C(0x0e30a820), // SMAXV。
        UINT32_C(0x2e30a820), // UMAXV。
        UINT32_C(0x0e31a820), // SMINV。
        UINT32_C(0x2e31a820), // UMINV。
        UINT32_C(0x2e31b820), // bit 29 保留编码。
        UINT32_C(0x5ef1b820), // 标量整数 ADDP。
        UINT32_C(0x7e70d820), // 标量浮点 FADDP。
    };
    for (unsigned index = 0;
            index < sizeof(neighbors) / sizeof(neighbors[0]); index++) {
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(neighbors[index], &instruction);
        assert(!decoded || instruction.opcode != AARCH64_OP_ADVSIMD_ADDV);
    }
}

static void assert_neg_decode(dword_t word, byte_t width,
        byte_t element_size, byte_t rd, byte_t rn) {
    struct aarch64_decoded instruction = decode(word);
    assert(instruction.opcode == AARCH64_OP_ADVSIMD_NEG);
    assert(instruction.width == width);
    assert(instruction.operands.advsimd_unary.rd == rd);
    assert(instruction.operands.advsimd_unary.rn == rn);
    assert(instruction.operands.advsimd_unary.element_size == element_size);
}

static void test_neg_decode(void) {
    assert_neg_decode(UINT32_C(0x2e20b820), 64, 1, 0, 1);
    assert_neg_decode(UINT32_C(0x6e20b883), 128, 1, 3, 4);
    assert_neg_decode(UINT32_C(0x2e60b8c5), 64, 2, 5, 6);
    assert_neg_decode(UINT32_C(0x6e60b907), 128, 2, 7, 8);
    assert_neg_decode(UINT32_C(0x2ea0b949), 64, 4, 9, 10);
    assert_neg_decode(UINT32_C(0x6ea0b98b), 128, 4, 11, 12);
    assert_neg_decode(UINT32_C(0x6ee0bbdf), 128, 8, 31, 30);
    // GCC cc1 实际触发的 2S 指令。
    assert_neg_decode(UINT32_C(0x2ea0bbfd), 64, 4, 29, 31);

    assert((ADVSIMD_NEG_FIXED_MASK & ADVSIMD_NEG_VARIABLE_MASK) == 0);
    assert((ADVSIMD_NEG_FIXED_MASK | ADVSIMD_NEG_VARIABLE_MASK) ==
            UINT32_MAX);
    unsigned decoded_count = 0;
    unsigned reserved_count = 0;
    for (unsigned q = 0; q < 2; q++) {
        for (unsigned size = 0; size < 4; size++) {
            for (unsigned rn = 0; rn < 32; rn++) {
                for (unsigned rd = 0; rd < 32; rd++) {
                    struct aarch64_decoded instruction;
                    bool decoded = aarch64_decode(encode_neg(q,
                            (byte_t) size, (byte_t) rn, (byte_t) rd),
                            &instruction);
                    bool expected = q != 0 || size != 3;
                    assert(decoded == expected);
                    if (!expected) {
                        reserved_count++;
                        continue;
                    }
                    decoded_count++;
                    assert(instruction.opcode == AARCH64_OP_ADVSIMD_NEG);
                    assert(instruction.width == (q ? 128 : 64));
                    assert(instruction.operands.advsimd_unary.rd == rd);
                    assert(instruction.operands.advsimd_unary.rn == rn);
                    assert(instruction.operands.advsimd_unary.element_size ==
                            (1U << size));
                }
            }
        }
    }
    assert(decoded_count == 7168);
    assert(reserved_count == 1024);

    dword_t base = encode_neg(true, 3, 31, 29);
    for (unsigned bit = 0; bit < 32; bit++) {
        if ((ADVSIMD_NEG_FIXED_MASK & (UINT32_C(1) << bit)) == 0)
            continue;
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(base ^ (UINT32_C(1) << bit),
                &instruction);
        assert(!decoded || !is_vector_neg(&instruction));
    }

    static const dword_t neighbors[] = {
        UINT32_C(0x0e20b820), // ABS。
        UINT32_C(0x0e207820), // SQABS。
        UINT32_C(0x2e207820), // SQNEG。
        UINT32_C(0x0e209820), // CMEQ #0。
        UINT32_C(0x2e205820), // MVN/NOT。
        UINT32_C(0x2ea0f820), // 向量浮点 FNEG。
        UINT32_C(0x7ee0b820), // 标量整数 NEG D。
    };
    for (unsigned index = 0;
            index < sizeof(neighbors) / sizeof(neighbors[0]); index++) {
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(neighbors[index], &instruction);
        assert(!decoded || !is_vector_neg(&instruction));
    }
}

static void assert_scalar_addp_decode(
        dword_t word, byte_t rd, byte_t rn) {
    struct aarch64_decoded instruction = decode(word);
    assert(instruction.opcode == AARCH64_OP_ADVSIMD_ADDP_SCALAR);
    assert(instruction.width == 64);
    assert(instruction.operands.advsimd_unary.rd == rd);
    assert(instruction.operands.advsimd_unary.rn == rn);
}

static void test_scalar_addp_decode(void) {
    assert_scalar_addp_decode(UINT32_C(0x5ef1b820), 0, 1);
    assert_scalar_addp_decode(UINT32_C(0x5ef1bbbf), 31, 29);
    assert_scalar_addp_decode(UINT32_C(0x5ef1bbff), 31, 31);

    assert((ADVSIMD_ADDP_SCALAR_FIXED_MASK &
            ADVSIMD_ADDP_SCALAR_VARIABLE_MASK) == 0);
    assert((ADVSIMD_ADDP_SCALAR_FIXED_MASK |
            ADVSIMD_ADDP_SCALAR_VARIABLE_MASK) == UINT32_MAX);
    unsigned decoded_count = 0;
    for (unsigned rn = 0; rn < 32; rn++) {
        for (unsigned rd = 0; rd < 32; rd++) {
            assert_scalar_addp_decode(
                    encode_scalar_addp((byte_t) rn, (byte_t) rd),
                    (byte_t) rd, (byte_t) rn);
            decoded_count++;
        }
    }
    assert(decoded_count == 1024);

    const dword_t base = encode_scalar_addp(29, 31);
    for (unsigned bit = 0; bit < 32; bit++) {
        if ((ADVSIMD_ADDP_SCALAR_FIXED_MASK &
                (UINT32_C(1) << bit)) == 0)
            continue;
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(
                base ^ (UINT32_C(1) << bit), &instruction);
        assert(!decoded ||
                instruction.opcode != AARCH64_OP_ADVSIMD_ADDP_SCALAR);
    }

    // 标量整数 ADDP 只有 2D arrangement。
    for (unsigned size = 0; size < 3; size++) {
        dword_t word = (base & ~UINT32_C(0x00c00000)) |
                (dword_t) size << 22;
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(word, &instruction);
        assert(!decoded ||
                instruction.opcode != AARCH64_OP_ADVSIMD_ADDP_SCALAR);
    }

    static const dword_t neighbors[] = {
        UINT32_C(0x4ee2bc20), // 三操作数向量 ADDP。
        UINT32_C(0x4eb1b820), // 向量横向 ADDV。
        UINT32_C(0x7e30d820), // 标量浮点 FADDP S。
        UINT32_C(0x7e70d820), // 标量浮点 FADDP D。
        UINT32_C(0x7e70f820), // 标量浮点 FMAXP D。
        UINT32_C(0x7ef0f820), // 标量浮点 FMINP D。
    };
    for (unsigned index = 0;
            index < sizeof(neighbors) / sizeof(neighbors[0]); index++) {
        struct aarch64_decoded instruction;
        bool decoded = aarch64_decode(neighbors[index], &instruction);
        assert(!decoded ||
                instruction.opcode != AARCH64_OP_ADVSIMD_ADDP_SCALAR);
    }
}

static union aarch64_vector_reg reference_add(
        union aarch64_vector_reg left, union aarch64_vector_reg right,
        byte_t width, byte_t element_size) {
    union aarch64_vector_reg result = {0};
    unsigned bytes = width / 8;
    if (element_size == 1) {
        for (unsigned lane = 0; lane < bytes; lane++)
            result.b[lane] = (byte_t) (left.b[lane] + right.b[lane]);
    } else if (element_size == 2) {
        for (unsigned lane = 0; lane < bytes / 2; lane++)
            result.h[lane] = (word_t) (left.h[lane] + right.h[lane]);
    } else if (element_size == 4) {
        for (unsigned lane = 0; lane < bytes / 4; lane++)
            result.s[lane] = left.s[lane] + right.s[lane];
    } else {
        for (unsigned lane = 0; lane < bytes / 8; lane++)
            result.d[lane] = left.d[lane] + right.d[lane];
    }
    return result;
}

static void test_execution_space(void) {
    static const struct {
        byte_t rd;
        byte_t rn;
        byte_t rm;
    } registers[] = {
        {0, 1, 2},
        {1, 1, 2},
        {2, 1, 2},
        {1, 1, 1},
        {31, 30, 29},
        {28, 28, 31},
    };
    for (unsigned q = 0; q < 2; q++) {
        for (unsigned size = 0; size < 4; size++) {
            if (q == 0 && size == 3)
                continue;
            byte_t width = q ? 128 : 64;
            byte_t element_size = (byte_t) (1U << size);
            for (unsigned form = 0; form <
                    sizeof(registers) / sizeof(registers[0]); form++) {
                struct cpu_state cpu = {
                    .pc = UINT64_C(0x1000),
                    .sp = UINT64_C(0x1122334455667788),
                    .nzcv = UINT32_C(0xa0000000),
                    .fpcr = UINT32_C(0x01000000),
                    .fpsr = UINT32_C(0x08000000),
                };
                union aarch64_vector_reg left = {
                    .d = {UINT64_C(0xff00fffffffffffe),
                            UINT64_C(0x7fffffffffffffff)},
                };
                union aarch64_vector_reg right = {
                    .d = {UINT64_C(0x0101000100000005),
                            UINT64_C(0x8000000000000001)},
                };
                const byte_t rd = registers[form].rd;
                const byte_t rn = registers[form].rn;
                const byte_t rm = registers[form].rm;
                if (rn == rm)
                    right = left;
                cpu.v[rn] = left;
                cpu.v[rm] = right;
                cpu.v[27].d[0] = UINT64_C(0x13579bdf2468ace0);
                cpu.v[27].d[1] = UINT64_C(0x02468ace13579bdf);

                union aarch64_vector_reg expected = reference_add(
                        left, right, width, element_size);
                execute_instruction(&cpu, encode(q, (byte_t) size,
                        rm, rn, rd));
                assert(memcmp(&cpu.v[rd], &expected, sizeof(expected)) == 0);
                if (rd != 27) {
                    assert(cpu.v[27].d[0] ==
                            UINT64_C(0x13579bdf2468ace0));
                    assert(cpu.v[27].d[1] ==
                            UINT64_C(0x02468ace13579bdf));
                }
                assert(cpu.pc == UINT64_C(0x1004));
                assert(cpu.sp == UINT64_C(0x1122334455667788));
                assert(cpu.nzcv == UINT32_C(0xa0000000));
                assert(cpu.fpcr == UINT32_C(0x01000000));
                assert(cpu.fpsr == UINT32_C(0x08000000));
            }
        }
    }
}

static void assert_scalar_add_execution(byte_t rm, byte_t rn, byte_t rd,
        qword_t left, qword_t right) {
    struct cpu_state cpu = {
        .cycle = UINT64_C(0x123456789abcdef0),
        .sp = UINT64_C(0x1122334455667788),
        .pc = UINT64_C(0x1800),
        .nzcv = UINT32_C(0xa0000000),
        .fpcr = UINT32_C(0x01000000),
        .fpsr = UINT32_C(0x08000010),
        .tpidr_el0 = UINT64_C(0x8877665544332211),
        .segfault_addr = UINT64_C(0x1020304050607080),
        .segfault_was_write = true,
        .trapno = UINT32_C(0x12345678),
        .single_step = true,
        ._poked = true,
    };
    for (unsigned reg = 0; reg < 31; reg++)
        cpu.x[reg] = UINT64_C(0x0102030405060708) +
                reg * UINT64_C(0x1111111111111111);
    for (unsigned reg = 0; reg < 32; reg++) {
        cpu.v[reg].d[0] = UINT64_C(0x1020304050607080) ^
                (reg * UINT64_C(0x0101010101010101));
        cpu.v[reg].d[1] = UINT64_C(0x8877665544332211) +
                reg * UINT64_C(0x0010001000100010);
    }

    cpu.v[rd].q = ~(__uint128_t) 0;
    if (rn == rm)
        right = left;
    cpu.v[rn] = (union aarch64_vector_reg) {
        .d = {left, UINT64_C(0xaaaaaaaaaaaaaaaa)},
    };
    cpu.v[rm] = (union aarch64_vector_reg) {
        .d = {right, UINT64_C(0x5555555555555555)},
    };

    const qword_t actual_left = cpu.v[rn].d[0];
    const qword_t actual_right = cpu.v[rm].d[0];
    struct cpu_state expected = cpu;
    expected.v[rd] = (union aarch64_vector_reg) {
        .d = {actual_left + actual_right, 0},
    };
    expected.pc += 4;

    execute_instruction(&cpu, encode_scalar_add(rm, rn, rd));
    assert(memcmp(&cpu, &expected, sizeof(cpu)) == 0);
}

static void test_scalar_add_execution(void) {
    for (unsigned rm = 0; rm < 32; rm++) {
        for (unsigned rn = 0; rn < 32; rn++) {
            for (unsigned rd = 0; rd < 32; rd++) {
                qword_t left = UINT64_C(0xfedcba9876543210) ^
                        (rn * UINT64_C(0x0101010101010101));
                qword_t right = UINT64_C(0x0123456789abcdef) +
                        rm * UINT64_C(0x0010001000100010);
                assert_scalar_add_execution(
                        (byte_t) rm, (byte_t) rn, (byte_t) rd,
                        left, right);
            }
        }
    }

    static const qword_t boundaries[][2] = {
        {0, 0},
        {UINT64_MAX, 1},
        {UINT64_C(0x8000000000000000),
                UINT64_C(0x8000000000000000)},
        {UINT64_MAX, UINT64_MAX},
        {UINT64_C(0x0000000000000105),
                UINT64_C(0x00004488cd115599)},
    };
    static const struct {
        byte_t rm;
        byte_t rn;
        byte_t rd;
    } registers[] = {
        {2, 1, 0},
        {2, 1, 1},
        {2, 1, 2},
        {1, 1, 2},
        {31, 31, 31},
        {30, 31, 31},
    };
    for (unsigned value = 0;
            value < sizeof(boundaries) / sizeof(boundaries[0]); value++) {
        for (unsigned form = 0;
                form < sizeof(registers) / sizeof(registers[0]); form++) {
            assert_scalar_add_execution(
                    registers[form].rm,
                    registers[form].rn,
                    registers[form].rd,
                    boundaries[value][0],
                    boundaries[value][1]);
        }
    }
}

static void assert_scalar_addp_execution(byte_t rn, byte_t rd,
        qword_t left, qword_t right) {
    struct cpu_state cpu = {
        .cycle = UINT64_C(0x123456789abcdef0),
        .sp = UINT64_C(0x1122334455667788),
        .pc = UINT64_C(0x2000),
        .nzcv = UINT32_C(0xa0000000),
        .fpcr = UINT32_C(0x01000000),
        .fpsr = UINT32_C(0x08000010),
        .tpidr_el0 = UINT64_C(0x8877665544332211),
        .segfault_addr = UINT64_C(0x1020304050607080),
        .segfault_was_write = true,
        .trapno = UINT32_C(0x12345678),
        .single_step = true,
        ._poked = true,
    };
    cpu.x[0] = UINT64_C(0xfedcba9876543210);
    for (unsigned reg = 0; reg < 32; reg++) {
        cpu.v[reg].d[0] = UINT64_C(0x0102030405060708) +
                reg * UINT64_C(0x1111111111111111);
        cpu.v[reg].d[1] = UINT64_C(0xf0e0d0c0b0a09080) ^
                (reg * UINT64_C(0x0101010101010101));
    }
    if (rd != rn)
        cpu.v[rd].q = ~(__uint128_t) 0;
    cpu.v[rn].d[0] = left;
    cpu.v[rn].d[1] = right;

    struct cpu_state expected = cpu;
    expected.v[rd] = (union aarch64_vector_reg) {
        .d = {left + right, 0},
    };
    expected.pc += 4;

    execute_instruction(&cpu, encode_scalar_addp(rn, rd));
    assert(memcmp(&cpu, &expected, sizeof(cpu)) == 0);
}

static void test_scalar_addp_execution(void) {
    for (unsigned rn = 0; rn < 32; rn++) {
        for (unsigned rd = 0; rd < 32; rd++) {
            qword_t left = UINT64_MAX -
                    rn * UINT64_C(0x0102030405060708);
            qword_t right = UINT64_C(0x8000000000000001) +
                    rd * UINT64_C(0x0001000100010001);
            assert_scalar_addp_execution(
                    (byte_t) rn, (byte_t) rd, left, right);
        }
    }

    static const qword_t boundaries[][2] = {
        {0, 0},
        {1, 2},
        {UINT64_MAX, 1},
        {UINT64_C(0x8000000000000000),
                UINT64_C(0x8000000000000000)},
        {UINT64_C(0x7fffffffffffffff),
                UINT64_C(0x7fffffffffffffff)},
    };
    static const byte_t registers[][2] = {
        {1, 2},
        {2, 2},
        {29, 31},
        {31, 29},
        {31, 31},
    };
    for (unsigned value = 0;
            value < sizeof(boundaries) / sizeof(boundaries[0]); value++) {
        for (unsigned form = 0;
                form < sizeof(registers) / sizeof(registers[0]); form++) {
            assert_scalar_addp_execution(
                    registers[form][0], registers[form][1],
                    boundaries[value][0], boundaries[value][1]);
        }
    }

    assert_scalar_addp_execution(
            29, 31, UINT64_C(0x7f7f7f7f7f7e7f7f),
            UINT64_C(0x7f7f7f7f7f7f7f7f));
}

static union aarch64_vector_reg reference_addv(
        union aarch64_vector_reg source, byte_t width,
        byte_t element_size) {
    unsigned lanes = width / (element_size * 8);
    qword_t sum = 0;
    for (unsigned lane = 0; lane < lanes; lane++) {
        if (element_size == 1)
            sum += source.b[lane];
        else if (element_size == 2)
            sum += source.h[lane];
        else
            sum += source.s[lane];
    }

    union aarch64_vector_reg result = {0};
    if (element_size == 1)
        result.b[0] = (byte_t) sum;
    else if (element_size == 2)
        result.h[0] = (word_t) sum;
    else
        result.s[0] = (dword_t) sum;
    return result;
}

static void assert_addv_execution(bool q, byte_t size,
        byte_t rn, byte_t rd, union aarch64_vector_reg source) {
    struct cpu_state cpu = {
        .cycle = UINT64_C(0x123456789abcdef0),
        .sp = UINT64_C(0x1122334455667788),
        .pc = UINT64_C(0x3000),
        .nzcv = UINT32_C(0xa0000000),
        .fpcr = UINT32_C(0x01000000),
        .fpsr = UINT32_C(0x08000010),
        .tpidr_el0 = UINT64_C(0x8877665544332211),
        .segfault_addr = UINT64_C(0x1020304050607080),
        .segfault_was_write = true,
        .trapno = UINT32_C(0x12345678),
        .single_step = true,
        ._poked = true,
    };
    cpu.x[0] = UINT64_C(0xfedcba9876543210);
    for (unsigned reg = 0; reg < 32; reg++) {
        cpu.v[reg].d[0] = UINT64_C(0x0102030405060708) +
                reg * UINT64_C(0x1111111111111111);
        cpu.v[reg].d[1] = UINT64_C(0xf0e0d0c0b0a09080) ^
                (reg * UINT64_C(0x0101010101010101));
    }
    if (rd != rn)
        cpu.v[rd].q = ~(__uint128_t) 0;
    cpu.v[rn] = source;

    byte_t width = q ? 128 : 64;
    byte_t element_size = (byte_t) (1U << size);
    struct cpu_state expected = cpu;
    expected.v[rd] = reference_addv(source, width, element_size);
    expected.pc += 4;

    execute_instruction(&cpu, encode_addv(q, size, rn, rd));
    assert(memcmp(&cpu, &expected, sizeof(cpu)) == 0);
}

static void test_addv_execution(void) {
    const union aarch64_vector_reg source = {
        .d = {
            UINT64_C(0x80017fff0001ffff),
            UINT64_C(0x678aaaaaedcc1234),
        },
    };
    for (unsigned q = 0; q < 2; q++) {
        for (unsigned size = 0; size < 3; size++) {
            if (!q && size == 2)
                continue;
            for (unsigned rn = 0; rn < 32; rn++) {
                for (unsigned rd = 0; rd < 32; rd++) {
                    assert_addv_execution(q, (byte_t) size,
                            (byte_t) rn, (byte_t) rd, source);
                }
            }
        }
    }

    // 8H 自别名覆盖全部 lane、模 16 位回绕和标量高位清零。
    assert_addv_execution(true, 1, 31, 31,
            (union aarch64_vector_reg) {
                .d = {
                    UINT64_C(0x80017fff0001ffff),
                    UINT64_C(0x678aaaaaedcc1234),
                },
            });
}

static union aarch64_vector_reg reference_neg(
        union aarch64_vector_reg source, byte_t width,
        byte_t element_size) {
    unsigned lanes = width / (element_size * 8);
    union aarch64_vector_reg result = {0};
    for (unsigned lane = 0; lane < lanes; lane++) {
        if (element_size == 1) {
            result.b[lane] =
                    (byte_t) (UINT64_C(0) - source.b[lane]);
        } else if (element_size == 2) {
            result.h[lane] =
                    (word_t) (UINT64_C(0) - source.h[lane]);
        } else if (element_size == 4) {
            result.s[lane] =
                    (dword_t) (UINT64_C(0) - source.s[lane]);
        } else {
            result.d[lane] = UINT64_C(0) - source.d[lane];
        }
    }
    return result;
}

static void assert_neg_execution(bool q, byte_t size,
        byte_t rn, byte_t rd, union aarch64_vector_reg source) {
    struct cpu_state cpu = {
        .cycle = UINT64_C(0x123456789abcdef0),
        .sp = UINT64_C(0x1122334455667788),
        .pc = UINT64_C(0x4000),
        .nzcv = UINT32_C(0xa0000000),
        .fpcr = UINT32_C(0x01000000),
        .fpsr = UINT32_C(0x08000010),
        .tpidr_el0 = UINT64_C(0x8877665544332211),
        .segfault_addr = UINT64_C(0x1020304050607080),
        .segfault_was_write = true,
        .trapno = UINT32_C(0x12345678),
        .single_step = true,
        ._poked = true,
    };
    cpu.x[0] = UINT64_C(0xfedcba9876543210);
    for (unsigned reg = 0; reg < 32; reg++) {
        cpu.v[reg].d[0] = UINT64_C(0x0102030405060708) +
                reg * UINT64_C(0x1111111111111111);
        cpu.v[reg].d[1] = UINT64_C(0xf0e0d0c0b0a09080) ^
                (reg * UINT64_C(0x0101010101010101));
    }
    if (rd != rn)
        cpu.v[rd].q = ~(__uint128_t) 0;
    cpu.v[rn] = source;

    byte_t width = q ? 128 : 64;
    byte_t element_size = (byte_t) (1U << size);
    struct cpu_state expected = cpu;
    expected.v[rd] = reference_neg(source, width, element_size);
    expected.pc += 4;

    execute_instruction(&cpu, encode_neg(q, size, rn, rd));
    assert(memcmp(&cpu, &expected, sizeof(cpu)) == 0);
}

static void test_neg_execution(void) {
    const union aarch64_vector_reg source = {
        .d = {
            UINT64_C(0x800000007fffffff),
            UINT64_C(0xffffffffffffffff),
        },
    };
    for (unsigned q = 0; q < 2; q++) {
        for (unsigned size = 0; size < 4; size++) {
            if (!q && size == 3)
                continue;
            for (unsigned rn = 0; rn < 32; rn++) {
                for (unsigned rd = 0; rd < 32; rd++) {
                    assert_neg_execution(q, (byte_t) size,
                            (byte_t) rn, (byte_t) rd, source);
                }
            }
        }
    }

    static const union aarch64_vector_reg boundaries[] = {
        {.d = {0, 0}},
        {.d = {UINT64_MAX, UINT64_MAX}},
        {.d = {UINT64_C(0x8000000000000000), UINT64_C(1)}},
        {.d = {UINT64_C(0x55aa55aa55aa55aa),
                UINT64_C(0xaa55aa55aa55aa55)}},
    };
    for (unsigned index = 0;
            index < sizeof(boundaries) / sizeof(boundaries[0]); index++) {
        assert_neg_execution(true, 3, 31, 31, boundaries[index]);
        assert_neg_execution(false, 2, 31, 29, boundaries[index]);
    }
}

static void test_umaxv(void) {
    struct cpu_state cpu = {0};
    cpu.v[31].b[8] = 0xfe;
    cpu.v[31].b[15] = 0x7f;
    execute_instruction(&cpu, UINT32_C(0x6e30abff));
    assert(cpu.v[31].q == 0xfe);
    cpu.v[31].s[2] = UINT32_C(0x80000000);
    execute_instruction(&cpu, UINT32_C(0x6eb0abff));
    assert(cpu.v[31].q == UINT32_C(0x80000000));
    cpu.v[31].h[5] = 0xffff;
    cpu.v[31].h[2] = 0x8001;
    execute_instruction(&cpu, UINT32_C(0x2e70abff));
    assert(cpu.v[31].q == 0x8001);
    struct aarch64_decoded instruction;
    assert(!aarch64_decode(UINT32_C(0x2eb0abff), &instruction));
    assert(!aarch64_decode(UINT32_C(0x6ef0abff), &instruction));
}

int main(void) {
    test_umaxv();
    test_llvm_vectors();
    test_encoding_space();
    test_fixed_bits();
    test_scalar_add_decode();
    test_addv_decode();
    test_neg_decode();
    test_scalar_addp_decode();
    test_execution_space();
    test_scalar_add_execution();
    test_scalar_addp_execution();
    test_addv_execution();
    test_neg_execution();
    return 0;
}
