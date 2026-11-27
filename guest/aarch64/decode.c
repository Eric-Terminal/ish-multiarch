#include "guest/aarch64/decode.h"

static int64_t sign_extend(dword_t immediate, byte_t bits) {
    int64_t value = immediate;
    if (immediate & (UINT32_C(1) << (bits - 1)))
        value -= INT64_C(1) << bits;
    return value;
}

static int64_t sign_extend_branch(dword_t immediate, byte_t bits) {
    return sign_extend(immediate, bits) * 4;
}

struct aarch64_bit_masks {
    qword_t write;
    qword_t top;
};

static qword_t low_ones(unsigned count) {
    return count == 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
}

static qword_t rotate_right(qword_t value, unsigned amount,
        unsigned width) {
    qword_t mask = low_ones(width);
    value &= mask;
    if (amount == 0)
        return value;
    return ((value >> amount) | (value << (width - amount))) & mask;
}

static qword_t replicate_element(qword_t element, unsigned element_size,
        byte_t width) {
    qword_t result = 0;
    for (unsigned offset = 0; offset < width; offset += element_size)
        result |= element << offset;
    return result;
}

static qword_t expand_fp_immediate(byte_t immediate, byte_t width) {
    unsigned exponent_width = width == 32 ? 8 : 11;
    unsigned fraction_width = width == 32 ? 23 : 52;
    bool selector = (immediate & UINT32_C(0x40)) != 0;
    // VFPExpandImm 用 selector 的反码起始指数，再复制 selector 填满中段。
    qword_t exponent = (qword_t) !selector << (exponent_width - 1);
    if (selector)
        exponent |= low_ones(exponent_width - 3) << 2;
    exponent |= (immediate >> 4) & UINT32_C(3);
    qword_t sign = (qword_t) (immediate >> 7) << (width - 1);
    qword_t fraction = (qword_t) (immediate & UINT32_C(0xf)) <<
            (fraction_width - 4);
    return sign | exponent << fraction_width | fraction;
}

static bool decode_bit_masks(bool n, byte_t imms, byte_t immr,
        byte_t width, bool immediate, struct aarch64_bit_masks *masks) {

    unsigned pattern = ((unsigned) n << 6) |
            ((~(unsigned) imms) & UINT32_C(0x3f));
    // Arm 只为 2 到 64 位的元素定义逻辑立即数。
    if (pattern < 2)
        return false;
    unsigned length = 0;
    for (unsigned value = pattern; value > 1; value >>= 1)
        length++;

    unsigned element_size = 1U << length;
    if (element_size > width)
        return false;
    unsigned levels = element_size - 1;
    unsigned s = (unsigned) imms & levels;
    if (immediate && s == levels)
        return false;
    unsigned r = (unsigned) immr & levels;
    unsigned d = (s - r) & levels;

    qword_t write_element = rotate_right(low_ones(s + 1), r,
            element_size);
    qword_t top_element = low_ones(d + 1);
    masks->write = replicate_element(write_element, element_size, width);
    masks->top = replicate_element(top_element, element_size, width);
    return true;
}

static bool decode_scalar_transfer(byte_t size, byte_t operation,
        bool *load, bool *signed_load, byte_t *register_width) {
    if (operation >= 2 && (size == 8 || (size == 4 && operation == 3)))
        return false;
    *load = operation != 0;
    *signed_load = operation >= 2;
    *register_width = operation == 2 || size == 8 ? 64 : 32;
    return true;
}

static bool decode_simd_transfer(byte_t size_field, byte_t operation,
        bool *load, byte_t *size) {
    bool quadword = (operation & 2) != 0;
    if (quadword && size_field != 0)
        return false;
    byte_t scale = quadword ? 4 : size_field;
    *load = (operation & 1) != 0;
    *size = (byte_t) (1U << scale);
    return true;
}

bool aarch64_decode(dword_t word, struct aarch64_decoded *decoded) {
    // guest 未公布 PAuth/BTI 能力；架构放在 HINT 空间的兼容编码必须无副作用退休。
    bool noop_hint;
    switch (word) {
        case UINT32_C(0xd503201f): // NOP
        case UINT32_C(0xd50320ff): // XPACLRI
        case UINT32_C(0xd503211f): // PACIA1716
        case UINT32_C(0xd503215f): // PACIB1716
        case UINT32_C(0xd503219f): // AUTIA1716
        case UINT32_C(0xd50321df): // AUTIB1716
        case UINT32_C(0xd503231f): // PACIAZ
        case UINT32_C(0xd503233f): // PACIASP
        case UINT32_C(0xd503235f): // PACIBZ
        case UINT32_C(0xd503237f): // PACIBSP
        case UINT32_C(0xd503239f): // AUTIAZ
        case UINT32_C(0xd50323bf): // AUTIASP
        case UINT32_C(0xd50323df): // AUTIBZ
        case UINT32_C(0xd50323ff): // AUTIBSP
            noop_hint = true;
            break;
        default:
            noop_hint = (word & UINT32_C(0xffffff3f)) ==
                    UINT32_C(0xd503241f); // BTI、BTI c、BTI j、BTI jc
            break;
    }
    if (noop_hint) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_NOP,
            .width = 64,
        };
        return true;
    }

    dword_t barrier = word & UINT32_C(0xfffff0ff);
    if (barrier == UINT32_C(0xd503305f) ||
            barrier == UINT32_C(0xd503309f) ||
            barrier == UINT32_C(0xd50330bf) ||
            barrier == UINT32_C(0xd50330df)) {
        enum aarch64_opcode opcode;
        if (barrier == UINT32_C(0xd503305f))
            opcode = AARCH64_OP_CLREX;
        else if (barrier == UINT32_C(0xd503309f))
            opcode = AARCH64_OP_DSB;
        else if (barrier == UINT32_C(0xd50330bf))
            opcode = AARCH64_OP_DMB;
        else
            opcode = AARCH64_OP_ISB;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = 64,
        };
        return true;
    }

    if ((word & UINT32_C(0xffe0001f)) == UINT32_C(0xd4000001)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_SVC,
            .width = 64,
            .operands.exception.immediate =
                    (word >> 5) & UINT32_C(0xffff),
        };
        return true;
    }

    dword_t system_register = word & UINT32_C(0xffffffe0);
    if (system_register == UINT32_C(0xd53be000) ||
            system_register == UINT32_C(0xd53be040)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = system_register == UINT32_C(0xd53be000) ?
                    AARCH64_OP_MRS_CNTFRQ_EL0 : AARCH64_OP_MRS_CNTVCT_EL0,
            .width = 64,
            .operands.system_register.rt = word & 31,
        };
        return true;
    }
    if (system_register == UINT32_C(0xd53b0020)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_MRS_CTR_EL0,
            .width = 64,
            .operands.system_register.rt = word & 0x1f,
        };
        return true;
    }
    if (system_register == UINT32_C(0xd53b00e0)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_MRS_DCZID_EL0,
            .width = 64,
            .operands.system_register.rt = word & 0x1f,
        };
        return true;
    }
    if (system_register == UINT32_C(0xd53bd040) ||
            system_register == UINT32_C(0xd51bd040)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = system_register == UINT32_C(0xd53bd040) ?
                    AARCH64_OP_MRS_TPIDR_EL0 : AARCH64_OP_MSR_TPIDR_EL0,
            .width = 64,
            .operands.system_register.rt = word & 0x1f,
        };
        return true;
    }
    if (system_register == UINT32_C(0xd53b4400) ||
            system_register == UINT32_C(0xd51b4400)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = system_register == UINT32_C(0xd53b4400) ?
                    AARCH64_OP_MRS_FPCR : AARCH64_OP_MSR_FPCR,
            .width = 64,
            .operands.system_register.rt = word & 0x1f,
        };
        return true;
    }
    if (system_register == UINT32_C(0xd53b4420) ||
            system_register == UINT32_C(0xd51b4420)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = system_register == UINT32_C(0xd53b4420) ?
                    AARCH64_OP_MRS_FPSR : AARCH64_OP_MSR_FPSR,
            .width = 64,
            .operands.system_register.rt = word & 0x1f,
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t width;
    } fmov_transfers[] = {
        {UINT32_C(0x1ee60000), AARCH64_OP_FMOV_GENERAL_FROM_SIMD, 16},
        {UINT32_C(0x1e260000), AARCH64_OP_FMOV_GENERAL_FROM_SIMD, 32},
        {UINT32_C(0x9e660000), AARCH64_OP_FMOV_GENERAL_FROM_SIMD, 64},
        {UINT32_C(0x9eae0000), AARCH64_OP_FMOV_GENERAL_FROM_SIMD_HIGH, 64},
        {UINT32_C(0x1ee70000), AARCH64_OP_FMOV_SIMD_FROM_GENERAL, 16},
        {UINT32_C(0x1e270000), AARCH64_OP_FMOV_SIMD_FROM_GENERAL, 32},
        {UINT32_C(0x9e670000), AARCH64_OP_FMOV_SIMD_FROM_GENERAL, 64},
        {UINT32_C(0x9eaf0000), AARCH64_OP_FMOV_SIMD_HIGH_FROM_GENERAL, 64},
        {UINT32_C(0x9ee60000), AARCH64_OP_FMOV_GENERAL_FROM_SIMD, 16},
        {UINT32_C(0x9ee70000), AARCH64_OP_FMOV_SIMD_FROM_GENERAL, 16},
    };
    dword_t fmov_transfer = word & UINT32_C(0xfffffc00);
    for (unsigned i = 0;
            i < sizeof(fmov_transfers) / sizeof(fmov_transfers[0]); i++) {
        if (fmov_transfer != fmov_transfers[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = fmov_transfers[i].opcode,
            .width = fmov_transfers[i].width,
            .operands.data_processing_1source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t source_width;
        byte_t destination_width;
    } integer_to_fp_conversions[] = {
        {UINT32_C(0x1e220000), AARCH64_OP_SCVTF_GENERAL, 32, 32},
        {UINT32_C(0x1e620000), AARCH64_OP_SCVTF_GENERAL, 32, 64},
        {UINT32_C(0x9e220000), AARCH64_OP_SCVTF_GENERAL, 64, 32},
        {UINT32_C(0x9e620000), AARCH64_OP_SCVTF_GENERAL, 64, 64},
        {UINT32_C(0x1e230000), AARCH64_OP_UCVTF_GENERAL, 32, 32},
        {UINT32_C(0x1e630000), AARCH64_OP_UCVTF_GENERAL, 32, 64},
        {UINT32_C(0x9e230000), AARCH64_OP_UCVTF_GENERAL, 64, 32},
        {UINT32_C(0x9e630000), AARCH64_OP_UCVTF_GENERAL, 64, 64},
    };
    dword_t integer_to_fp = word & UINT32_C(0xfffffc00);
    for (unsigned i = 0; i < sizeof(integer_to_fp_conversions) /
            sizeof(integer_to_fp_conversions[0]); i++) {
        if (integer_to_fp != integer_to_fp_conversions[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = integer_to_fp_conversions[i].opcode,
            .width = integer_to_fp_conversions[i].source_width,
            .operands.integer_to_fp = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .destination_width =
                        integer_to_fp_conversions[i].destination_width,
                .fraction_bits = 0,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t source_width;
        byte_t destination_width;
    } fixed_integer_to_fp_conversions[] = {
        {UINT32_C(0x1e020000), AARCH64_OP_SCVTF_GENERAL, 32, 32},
        {UINT32_C(0x1e420000), AARCH64_OP_SCVTF_GENERAL, 32, 64},
        {UINT32_C(0x9e020000), AARCH64_OP_SCVTF_GENERAL, 64, 32},
        {UINT32_C(0x9e420000), AARCH64_OP_SCVTF_GENERAL, 64, 64},
        {UINT32_C(0x1e030000), AARCH64_OP_UCVTF_GENERAL, 32, 32},
        {UINT32_C(0x1e430000), AARCH64_OP_UCVTF_GENERAL, 32, 64},
        {UINT32_C(0x9e030000), AARCH64_OP_UCVTF_GENERAL, 64, 32},
        {UINT32_C(0x9e430000), AARCH64_OP_UCVTF_GENERAL, 64, 64},
    };
    dword_t fixed_integer_to_fp = word & UINT32_C(0xffff0000);
    for (unsigned i = 0; i < sizeof(fixed_integer_to_fp_conversions) /
            sizeof(fixed_integer_to_fp_conversions[0]); i++) {
        if (fixed_integer_to_fp !=
                fixed_integer_to_fp_conversions[i].bits)
            continue;
        byte_t fraction_bits =
                64 - (byte_t) ((word >> 10) & UINT32_C(0x3f));
        if (fraction_bits > fixed_integer_to_fp_conversions[i].source_width)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = fixed_integer_to_fp_conversions[i].opcode,
            .width = fixed_integer_to_fp_conversions[i].source_width,
            .operands.integer_to_fp = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .destination_width =
                        fixed_integer_to_fp_conversions[i].destination_width,
                .fraction_bits = fraction_bits,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t source_width;
        byte_t destination_width;
    } fp_to_integer_conversions[] = {
        {UINT32_C(0x1e380000), AARCH64_OP_FCVTZS_GENERAL, 32, 32},
        {UINT32_C(0x1e780000), AARCH64_OP_FCVTZS_GENERAL, 64, 32},
        {UINT32_C(0x9e380000), AARCH64_OP_FCVTZS_GENERAL, 32, 64},
        {UINT32_C(0x9e780000), AARCH64_OP_FCVTZS_GENERAL, 64, 64},
        {UINT32_C(0x1e390000), AARCH64_OP_FCVTZU_GENERAL, 32, 32},
        {UINT32_C(0x1e790000), AARCH64_OP_FCVTZU_GENERAL, 64, 32},
        {UINT32_C(0x9e390000), AARCH64_OP_FCVTZU_GENERAL, 32, 64},
        {UINT32_C(0x9e790000), AARCH64_OP_FCVTZU_GENERAL, 64, 64},
        {UINT32_C(0x1e310000), AARCH64_OP_FCVTMU_GENERAL, 32, 32},
        {UINT32_C(0x1e710000), AARCH64_OP_FCVTMU_GENERAL, 64, 32},
        {UINT32_C(0x9e310000), AARCH64_OP_FCVTMU_GENERAL, 32, 64},
        {UINT32_C(0x9e710000), AARCH64_OP_FCVTMU_GENERAL, 64, 64},
        {UINT32_C(0x1e300000), AARCH64_OP_FCVTMS_GENERAL, 32, 32},
        {UINT32_C(0x1e700000), AARCH64_OP_FCVTMS_GENERAL, 64, 32},
        {UINT32_C(0x9e300000), AARCH64_OP_FCVTMS_GENERAL, 32, 64},
        {UINT32_C(0x9e700000), AARCH64_OP_FCVTMS_GENERAL, 64, 64},
        {UINT32_C(0x1e200000), AARCH64_OP_FCVTNS_GENERAL, 32, 32},
        {UINT32_C(0x1e600000), AARCH64_OP_FCVTNS_GENERAL, 64, 32},
        {UINT32_C(0x9e200000), AARCH64_OP_FCVTNS_GENERAL, 32, 64},
        {UINT32_C(0x9e600000), AARCH64_OP_FCVTNS_GENERAL, 64, 64},
        {UINT32_C(0x1e210000), AARCH64_OP_FCVTNU_GENERAL, 32, 32},
        {UINT32_C(0x1e610000), AARCH64_OP_FCVTNU_GENERAL, 64, 32},
        {UINT32_C(0x9e210000), AARCH64_OP_FCVTNU_GENERAL, 32, 64},
        {UINT32_C(0x9e610000), AARCH64_OP_FCVTNU_GENERAL, 64, 64},
        {UINT32_C(0x1e280000), AARCH64_OP_FCVTPS_GENERAL, 32, 32},
        {UINT32_C(0x1e680000), AARCH64_OP_FCVTPS_GENERAL, 64, 32},
        {UINT32_C(0x9e280000), AARCH64_OP_FCVTPS_GENERAL, 32, 64},
        {UINT32_C(0x9e680000), AARCH64_OP_FCVTPS_GENERAL, 64, 64},
        {UINT32_C(0x1e290000), AARCH64_OP_FCVTPU_GENERAL, 32, 32},
        {UINT32_C(0x1e690000), AARCH64_OP_FCVTPU_GENERAL, 64, 32},
        {UINT32_C(0x9e290000), AARCH64_OP_FCVTPU_GENERAL, 32, 64},
        {UINT32_C(0x9e690000), AARCH64_OP_FCVTPU_GENERAL, 64, 64},
        {UINT32_C(0x1e240000), AARCH64_OP_FCVTAS_GENERAL, 32, 32},
        {UINT32_C(0x1e640000), AARCH64_OP_FCVTAS_GENERAL, 64, 32},
        {UINT32_C(0x9e240000), AARCH64_OP_FCVTAS_GENERAL, 32, 64},
        {UINT32_C(0x9e640000), AARCH64_OP_FCVTAS_GENERAL, 64, 64},
        {UINT32_C(0x1e250000), AARCH64_OP_FCVTAU_GENERAL, 32, 32},
        {UINT32_C(0x1e650000), AARCH64_OP_FCVTAU_GENERAL, 64, 32},
        {UINT32_C(0x9e250000), AARCH64_OP_FCVTAU_GENERAL, 32, 64},
        {UINT32_C(0x9e650000), AARCH64_OP_FCVTAU_GENERAL, 64, 64},
    };
    dword_t fp_to_integer = word & UINT32_C(0xfffffc00);
    for (unsigned i = 0; i < sizeof(fp_to_integer_conversions) /
            sizeof(fp_to_integer_conversions[0]); i++) {
        if (fp_to_integer != fp_to_integer_conversions[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = fp_to_integer_conversions[i].opcode,
            .width = fp_to_integer_conversions[i].source_width,
            .operands.fp_to_integer = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .destination_width =
                        fp_to_integer_conversions[i].destination_width,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t width;
    } scalar_fp_fused_operations[] = {
        {UINT32_C(0x1f000000), AARCH64_OP_FMADD_SCALAR, 32},
        {UINT32_C(0x1f400000), AARCH64_OP_FMADD_SCALAR, 64},
        {UINT32_C(0x1f008000), AARCH64_OP_FMSUB_SCALAR, 32},
        {UINT32_C(0x1f408000), AARCH64_OP_FMSUB_SCALAR, 64},
        {UINT32_C(0x1f200000), AARCH64_OP_FNMADD_SCALAR, 32},
        {UINT32_C(0x1f600000), AARCH64_OP_FNMADD_SCALAR, 64},
        {UINT32_C(0x1f208000), AARCH64_OP_FNMSUB_SCALAR, 32},
        {UINT32_C(0x1f608000), AARCH64_OP_FNMSUB_SCALAR, 64},
    };
    dword_t scalar_fp_fused = word & UINT32_C(0xffe08000);
    for (unsigned i = 0; i < sizeof(scalar_fp_fused_operations) /
            sizeof(scalar_fp_fused_operations[0]); i++) {
        if (scalar_fp_fused != scalar_fp_fused_operations[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = scalar_fp_fused_operations[i].opcode,
            .width = scalar_fp_fused_operations[i].width,
            .operands.data_processing_3source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .ra = (word >> 10) & 0x1f,
                .rm = (word >> 16) & 0x1f,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t width;
    } scalar_fp_binary_operations[] = {
        {UINT32_C(0x1e202800), AARCH64_OP_FADD_SCALAR, 32},
        {UINT32_C(0x1e602800), AARCH64_OP_FADD_SCALAR, 64},
        {UINT32_C(0x1e203800), AARCH64_OP_FSUB_SCALAR, 32},
        {UINT32_C(0x1e603800), AARCH64_OP_FSUB_SCALAR, 64},
        {UINT32_C(0x1e200800), AARCH64_OP_FMUL_SCALAR, 32},
        {UINT32_C(0x1e600800), AARCH64_OP_FMUL_SCALAR, 64},
        {UINT32_C(0x1e201800), AARCH64_OP_FDIV_SCALAR, 32},
        {UINT32_C(0x1e601800), AARCH64_OP_FDIV_SCALAR, 64},
        {UINT32_C(0x1e204800), AARCH64_OP_FMAX_SCALAR, 32},
        {UINT32_C(0x1e604800), AARCH64_OP_FMAX_SCALAR, 64},
        {UINT32_C(0x1e205800), AARCH64_OP_FMIN_SCALAR, 32},
        {UINT32_C(0x1e605800), AARCH64_OP_FMIN_SCALAR, 64},
        {UINT32_C(0x1e206800), AARCH64_OP_FMAXNM_SCALAR, 32},
        {UINT32_C(0x1e606800), AARCH64_OP_FMAXNM_SCALAR, 64},
        {UINT32_C(0x1e207800), AARCH64_OP_FMINNM_SCALAR, 32},
        {UINT32_C(0x1e607800), AARCH64_OP_FMINNM_SCALAR, 64},
    };
    dword_t scalar_fp_binary = word & UINT32_C(0xffe0fc00);
    for (unsigned i = 0; i < sizeof(scalar_fp_binary_operations) /
            sizeof(scalar_fp_binary_operations[0]); i++) {
        if (scalar_fp_binary != scalar_fp_binary_operations[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = scalar_fp_binary_operations[i].opcode,
            .width = scalar_fp_binary_operations[i].width,
            .operands.data_processing_2source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xffa00c00)) == UINT32_C(0x1e200c00)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_FCSEL_SCALAR,
            .width = (word & UINT32_C(0x00400000)) != 0 ? 64 : 32,
            .operands.conditional_select = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .condition = (word >> 12) & 0xf,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t width;
    } scalar_fp_conditional_comparisons[] = {
        {UINT32_C(0x1e200400), AARCH64_OP_FCCMP_SCALAR, 32},
        {UINT32_C(0x1e600400), AARCH64_OP_FCCMP_SCALAR, 64},
        {UINT32_C(0x1e200410), AARCH64_OP_FCCMPE_SCALAR, 32},
        {UINT32_C(0x1e600410), AARCH64_OP_FCCMPE_SCALAR, 64},
    };
    for (unsigned i = 0;
            i < sizeof(scalar_fp_conditional_comparisons) /
                    sizeof(scalar_fp_conditional_comparisons[0]); i++) {
        if ((word & UINT32_C(0xffe00c10)) !=
                scalar_fp_conditional_comparisons[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = scalar_fp_conditional_comparisons[i].opcode,
            .width = scalar_fp_conditional_comparisons[i].width,
            .operands.conditional_compare = {
                .rn = (word >> 5) & 0x1f,
                .operand = (word >> 16) & 0x1f,
                .condition = (word >> 12) & 0xf,
                .nzcv = word & 0xf,
                .immediate = false,
            },
        };
        return true;
    }

    dword_t scalar_fp_immediate = word & UINT32_C(0xffe01fe0);
    if (scalar_fp_immediate == UINT32_C(0x1e201000) ||
            scalar_fp_immediate == UINT32_C(0x1e601000)) {
        byte_t width = scalar_fp_immediate == UINT32_C(0x1e201000) ?
                32 : 64;
        byte_t immediate = (word >> 13) & UINT32_C(0xff);
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_FMOV_IMMEDIATE,
            .width = width,
            .operands.scalar_fp_immediate = {
                .rd = word & 0x1f,
                .immediate = expand_fp_immediate(immediate, width),
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        byte_t source_width;
        byte_t destination_width;
    } scalar_fp_conversions[] = {
        {UINT32_C(0x1e22c000), 32, 64},
        {UINT32_C(0x1e624000), 64, 32},
    };
    dword_t scalar_fp_conversion = word & UINT32_C(0xfffffc00);
    for (unsigned i = 0; i < sizeof(scalar_fp_conversions) /
            sizeof(scalar_fp_conversions[0]); i++) {
        if (scalar_fp_conversion != scalar_fp_conversions[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_FCVT_SCALAR,
            .width = scalar_fp_conversions[i].source_width,
            .operands.scalar_fp_conversion = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .destination_width =
                        scalar_fp_conversions[i].destination_width,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
        byte_t width;
    } scalar_fp_unary_operations[] = {
        {UINT32_C(0x1e204000), AARCH64_OP_FMOV_SCALAR, 32},
        {UINT32_C(0x1e604000), AARCH64_OP_FMOV_SCALAR, 64},
        {UINT32_C(0x1e214000), AARCH64_OP_FNEG_SCALAR, 32},
        {UINT32_C(0x1e614000), AARCH64_OP_FNEG_SCALAR, 64},
        {UINT32_C(0x1e20c000), AARCH64_OP_FABS_SCALAR, 32},
        {UINT32_C(0x1e60c000), AARCH64_OP_FABS_SCALAR, 64},
        {UINT32_C(0x1e254000), AARCH64_OP_FRINTM_SCALAR, 32},
        {UINT32_C(0x1e654000), AARCH64_OP_FRINTM_SCALAR, 64},
        {UINT32_C(0x1e244000), AARCH64_OP_FRINTN_SCALAR, 32},
        {UINT32_C(0x1e644000), AARCH64_OP_FRINTN_SCALAR, 64},
        {UINT32_C(0x1e24c000), AARCH64_OP_FRINTP_SCALAR, 32},
        {UINT32_C(0x1e64c000), AARCH64_OP_FRINTP_SCALAR, 64},
        {UINT32_C(0x1e25c000), AARCH64_OP_FRINTZ_SCALAR, 32},
        {UINT32_C(0x1e65c000), AARCH64_OP_FRINTZ_SCALAR, 64},
        {UINT32_C(0x1e264000), AARCH64_OP_FRINTA_SCALAR, 32},
        {UINT32_C(0x1e664000), AARCH64_OP_FRINTA_SCALAR, 64},
        {UINT32_C(0x1e274000), AARCH64_OP_FRINTX_SCALAR, 32},
        {UINT32_C(0x1e674000), AARCH64_OP_FRINTX_SCALAR, 64},
        {UINT32_C(0x1e27c000), AARCH64_OP_FRINTI_SCALAR, 32},
        {UINT32_C(0x1e67c000), AARCH64_OP_FRINTI_SCALAR, 64},
        {UINT32_C(0x1e21c000), AARCH64_OP_FSQRT_SCALAR, 32},
        {UINT32_C(0x1e61c000), AARCH64_OP_FSQRT_SCALAR, 64},
        {UINT32_C(0x5ea1b800), AARCH64_OP_FCVTZS_SCALAR, 32},
        {UINT32_C(0x5ee1b800), AARCH64_OP_FCVTZS_SCALAR, 64},
        {UINT32_C(0x7ea1b800), AARCH64_OP_FCVTZU_SCALAR, 32},
        {UINT32_C(0x7ee1b800), AARCH64_OP_FCVTZU_SCALAR, 64},
        {UINT32_C(0x5e21d800), AARCH64_OP_SCVTF_SCALAR, 32},
        {UINT32_C(0x5e61d800), AARCH64_OP_SCVTF_SCALAR, 64},
        {UINT32_C(0x7e21d800), AARCH64_OP_UCVTF_SCALAR, 32},
        {UINT32_C(0x7e61d800), AARCH64_OP_UCVTF_SCALAR, 64},
    };
    dword_t scalar_fp_unary = word & UINT32_C(0xfffffc00);
    for (unsigned i = 0; i < sizeof(scalar_fp_unary_operations) /
            sizeof(scalar_fp_unary_operations[0]); i++) {
        if (scalar_fp_unary != scalar_fp_unary_operations[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = scalar_fp_unary_operations[i].opcode,
            .width = scalar_fp_unary_operations[i].width,
            .operands.data_processing_1source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        dword_t mask;
        enum aarch64_opcode opcode;
        byte_t width;
        bool zero;
    } scalar_fp_comparisons[] = {
        {UINT32_C(0x1e202000), UINT32_C(0xffe0fc1f),
                AARCH64_OP_FCMP_SCALAR, 32, false},
        {UINT32_C(0x1e602000), UINT32_C(0xffe0fc1f),
                AARCH64_OP_FCMP_SCALAR, 64, false},
        {UINT32_C(0x1e202010), UINT32_C(0xffe0fc1f),
                AARCH64_OP_FCMPE_SCALAR, 32, false},
        {UINT32_C(0x1e602010), UINT32_C(0xffe0fc1f),
                AARCH64_OP_FCMPE_SCALAR, 64, false},
        {UINT32_C(0x1e202008), UINT32_C(0xfffffc1f),
                AARCH64_OP_FCMP_SCALAR, 32, true},
        {UINT32_C(0x1e602008), UINT32_C(0xfffffc1f),
                AARCH64_OP_FCMP_SCALAR, 64, true},
        {UINT32_C(0x1e202018), UINT32_C(0xfffffc1f),
                AARCH64_OP_FCMPE_SCALAR, 32, true},
        {UINT32_C(0x1e602018), UINT32_C(0xfffffc1f),
                AARCH64_OP_FCMPE_SCALAR, 64, true},
    };
    for (unsigned i = 0; i < sizeof(scalar_fp_comparisons) /
            sizeof(scalar_fp_comparisons[0]); i++) {
        if ((word & scalar_fp_comparisons[i].mask) !=
                scalar_fp_comparisons[i].bits)
            continue;
        *decoded = (struct aarch64_decoded) {
            .opcode = scalar_fp_comparisons[i].opcode,
            .width = scalar_fp_comparisons[i].width,
            .operands.scalar_fp_compare = {
                .rn = (word >> 5) & 0x1f,
                .rm = scalar_fp_comparisons[i].zero ? 0 :
                        (word >> 16) & 0x1f,
                .zero = scalar_fp_comparisons[i].zero,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xfffffc00)) == UINT32_C(0x5ef1b800)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_ADDP_SCALAR,
            .width = 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f3ffc00)) == UINT32_C(0x0e202800)) {
        byte_t size = (word >> 22) & 3;
        if (size == 3)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 29) & 1 ?
                    AARCH64_OP_ADVSIMD_UADDLP :
                    AARCH64_OP_ADVSIMD_SADDLP,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_pairwise_long = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .source_element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xffe0fc00)) == UINT32_C(0x5ee08400)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_ADD,
            .width = 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = 8,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xff20fc00)) == UINT32_C(0x7e202c00)) {
        byte_t size = (word >> 22) & 3;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_UQSUB_SCALAR,
            .width = (byte_t) (8U << size),
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f20fc00)) == UINT32_C(0x0e208400)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        // 64 位向量不存在单个 64 位 lane 的 ADD/SUB arrangement。
        if (!q && size == 3)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 29) & 1 ?
                    AARCH64_OP_ADVSIMD_SUB :
                    AARCH64_OP_ADVSIMD_ADD,
            .width = q ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbf20fc00)) == UINT32_C(0x0e209c00)) {
        byte_t size = (word >> 22) & 3;
        if (size == 3)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_MUL,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    static const struct {
        dword_t bits;
        enum aarch64_opcode opcode;
    } vector_fp_binary_operations[] = {
        {UINT32_C(0x0e20d400), AARCH64_OP_ADVSIMD_FADD},
        {UINT32_C(0x0ea0d400), AARCH64_OP_ADVSIMD_FSUB},
        {UINT32_C(0x2e20dc00), AARCH64_OP_ADVSIMD_FMUL},
    };
    for (unsigned i = 0; i < sizeof(vector_fp_binary_operations) /
            sizeof(vector_fp_binary_operations[0]); i++) {
        if ((word & UINT32_C(0xbfa0fc00)) != vector_fp_binary_operations[i].bits)
            continue;
        bool q = (word >> 30) & 1;
        bool double_precision = (word >> 22) & 1;
        if (double_precision && !q)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = vector_fp_binary_operations[i].opcode,
            .width = q ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = double_precision ? 8 : 4,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f20dc00)) == UINT32_C(0x0e201000)) {
        bool upper = ((word >> 30) & 1) != 0;
        bool is_unsigned = ((word >> 29) & 1) != 0;
        bool subtract = ((word >> 13) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        if (size == 3)
            return false;
        enum aarch64_opcode opcode;
        if (subtract && is_unsigned)
            opcode = upper ? AARCH64_OP_ADVSIMD_USUBW2 :
                    AARCH64_OP_ADVSIMD_USUBW;
        else if (subtract)
            opcode = upper ? AARCH64_OP_ADVSIMD_SSUBW2 :
                    AARCH64_OP_ADVSIMD_SSUBW;
        else if (is_unsigned)
            opcode = upper ? AARCH64_OP_ADVSIMD_UADDW2 :
                    AARCH64_OP_ADVSIMD_UADDW;
        else
            opcode = upper ? AARCH64_OP_ADVSIMD_SADDW2 :
                    AARCH64_OP_ADVSIMD_SADDW;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = 128,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    dword_t across_lanes = word & UINT32_C(0xbf3ffc00);
    if (across_lanes == UINT32_C(0x0e31b800) ||
            across_lanes == UINT32_C(0x2e30a800)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        // 这两种跨 lane 归约都不提供 2S、1D 或 2D 形式。
        if (size == 3 || (!q && size == 2))
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = across_lanes == UINT32_C(0x2e30a800) ?
                    AARCH64_OP_ADVSIMD_UMAXV : AARCH64_OP_ADVSIMD_ADDV,
            .width = q ? 128 : 64,
            .operands.advsimd_across_lanes = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f20fc00)) == UINT32_C(0x0e204400)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        // 64 位向量不存在单个 64 位 lane 的可变移位 arrangement。
        if (!q && size == 3)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 29) & 1 ?
                    AARCH64_OP_ADVSIMD_USHL :
                    AARCH64_OP_ADVSIMD_SSHL,
            .width = q ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xfffffc00)) == UINT32_C(0x7ee08800)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_CMGE_ZERO_SCALAR,
            .width = 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = 8,
            },
        };
        return true;
    }

    dword_t compare_zero = word & UINT32_C(0xbf3ffc00);
    if (compare_zero == UINT32_C(0x0e208800) ||
            compare_zero == UINT32_C(0x2e208800) ||
            compare_zero == UINT32_C(0x0e209800)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        // 整数向量与零比较不定义 1D 形式。
        if (!q && size == 3)
            return false;
        enum aarch64_opcode opcode = AARCH64_OP_ADVSIMD_CMGT_ZERO_VECTOR;
        if (compare_zero == UINT32_C(0x2e208800))
            opcode = AARCH64_OP_ADVSIMD_CMGE_ZERO_VECTOR;
        else if (compare_zero == UINT32_C(0x0e209800))
            opcode = AARCH64_OP_ADVSIMD_CMEQ_ZERO_VECTOR;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = q ? 128 : 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    dword_t compare = word & UINT32_C(0x9f20fc00);
    if (compare == UINT32_C(0x0e203400) ||
            compare == UINT32_C(0x0e203c00) ||
            compare == UINT32_C(0x0e208c00)) {
        bool q = ((word >> 30) & 1) != 0;
        bool u = ((word >> 29) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        if (!q && size == 3)
            return false;
        byte_t family = compare == UINT32_C(0x0e203400) ? 0 :
                compare == UINT32_C(0x0e203c00) ? 1 : 2;
        static const enum aarch64_opcode opcodes[3][2] = {
            {AARCH64_OP_ADVSIMD_CMGT, AARCH64_OP_ADVSIMD_CMHI},
            {AARCH64_OP_ADVSIMD_CMGE, AARCH64_OP_ADVSIMD_CMHS},
            {AARCH64_OP_ADVSIMD_CMTST, AARCH64_OP_ADVSIMD_CMEQ},
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[family][u],
            .width = q ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f20fc00)) == UINT32_C(0x0e201c00)) {
        byte_t operation = (byte_t) ((((word >> 29) & 1) << 2) |
                ((word >> 22) & 3));
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_ADVSIMD_AND,
            AARCH64_OP_ADVSIMD_BIC,
            AARCH64_OP_ADVSIMD_ORR,
            AARCH64_OP_ADVSIMD_ORN,
            AARCH64_OP_ADVSIMD_EOR,
            AARCH64_OP_ADVSIMD_BSL,
            AARCH64_OP_ADVSIMD_BIT,
            AARCH64_OP_ADVSIMD_BIF,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation],
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = 1,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f3ffc00)) == UINT32_C(0x0e200800)) {
        bool reverse_32 = ((word >> 29) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        if (size == 3 || (reverse_32 && size == 2))
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = reverse_32 ?
                    AARCH64_OP_ADVSIMD_REV32 :
                    AARCH64_OP_ADVSIMD_REV64,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbffffc00)) == UINT32_C(0x0e205800)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_CNT,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = 1,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbffffc00)) == UINT32_C(0x2e205800)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_NOT,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xfffffc00)) == UINT32_C(0x7ee0b800)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_NEG,
            .width = 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = 8,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbf3ffc00)) == UINT32_C(0x2e20b800)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        // 向量 NEG 不提供单个 64 位 lane 的 arrangement。
        if (!q && size == 3)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_NEG,
            .width = q ? 128 : 64,
            .operands.advsimd_unary = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f20f400)) == UINT32_C(0x0e20a400)) {
        bool u = ((word >> 29) & 1) != 0;
        bool minimum = ((word >> 11) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        if (size == 3)
            return false;
        static const enum aarch64_opcode opcodes[2][2] = {
            {AARCH64_OP_ADVSIMD_SMAXP, AARCH64_OP_ADVSIMD_UMAXP},
            {AARCH64_OP_ADVSIMD_SMINP, AARCH64_OP_ADVSIMD_UMINP},
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[minimum][u],
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbf208c00)) == UINT32_C(0x0e000800)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t size = (word >> 22) & 3;
        byte_t operation = (word >> 12) & 7;
        if ((!q && size == 3) || operation == 0 || operation == 4)
            return false;
        static const enum aarch64_opcode opcodes[2][3] = {
            {AARCH64_OP_ADVSIMD_UZP1, AARCH64_OP_ADVSIMD_TRN1,
                    AARCH64_OP_ADVSIMD_ZIP1},
            {AARCH64_OP_ADVSIMD_UZP2, AARCH64_OP_ADVSIMD_TRN2,
                    AARCH64_OP_ADVSIMD_ZIP2},
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation >> 2][(operation & 3) - 1],
            .width = q ? 128 : 64,
            .operands.advsimd_three_same = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .element_size = (byte_t) (1U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbfe08400)) == UINT32_C(0x2e000000)) {
        bool q = ((word >> 30) & 1) != 0;
        byte_t byte_offset = (word >> 11) & 0xf;
        if (!q && byte_offset >= 8)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_EXT,
            .width = q ? 128 : 64,
            .operands.advsimd_extract = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .byte_offset = byte_offset,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbfe08c00)) == UINT32_C(0x0e000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 12) & 1 ?
                    AARCH64_OP_ADVSIMD_TBX : AARCH64_OP_ADVSIMD_TBL,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_table = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .table_count = (byte_t) (((word >> 13) & 3) + 1),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xffe0fc00)) == UINT32_C(0x5e000400)) {
        byte_t imm5 = (word >> 16) & 0x1f;
        if ((imm5 & 0xf) == 0)
            return false;

        byte_t size_shift = 0;
        while ((imm5 & (1U << size_shift)) == 0)
            size_shift++;
        byte_t element_size = (byte_t) (1U << size_shift);
        byte_t index = imm5 >> (size_shift + 1);
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_DUP_ELEMENT,
            .width = (byte_t) (element_size * 8),
            .operands.advsimd_copy = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = element_size,
                .destination_index = index,
                .source_index = index,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9fe08400)) == UINT32_C(0x0e000400)) {
        bool q = ((word >> 30) & 1) != 0;
        bool op = ((word >> 29) & 1) != 0;
        byte_t imm5 = (word >> 16) & 0x1f;
        byte_t imm4 = (word >> 11) & 0xf;
        if ((imm5 & 0xf) == 0)
            return false;

        byte_t size_shift = 0;
        while ((imm5 & (1U << size_shift)) == 0)
            size_shift++;
        byte_t element_size = (byte_t) (1U << size_shift);
        byte_t index = imm5 >> (size_shift + 1);
        enum aarch64_opcode opcode;
        byte_t width;

        if (op) {
            if (!q)
                return false;
            opcode = AARCH64_OP_ADVSIMD_INS_ELEMENT;
            width = 128;
        } else if (imm4 == 0 || imm4 == 1) {
            if (!q && element_size == 8)
                return false;
            opcode = imm4 == 0 ? AARCH64_OP_ADVSIMD_DUP_ELEMENT :
                    AARCH64_OP_ADVSIMD_DUP_GENERAL;
            width = q ? 128 : 64;
        } else if (imm4 == 3) {
            if (!q)
                return false;
            opcode = AARCH64_OP_ADVSIMD_INS_GENERAL;
            width = 128;
        } else if (imm4 == 5) {
            if ((!q && element_size > 2) || (q && element_size > 4))
                return false;
            opcode = AARCH64_OP_ADVSIMD_SMOV;
            width = q ? 64 : 32;
        } else if (imm4 == 7) {
            if ((!q && element_size > 4) || (q && element_size != 8))
                return false;
            opcode = AARCH64_OP_ADVSIMD_UMOV;
            width = q ? 64 : 32;
        } else {
            return false;
        }

        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = width,
            .operands.advsimd_copy = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = element_size,
                .destination_index = index,
                .source_index = op ? imm4 >> size_shift : index,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9f80fc00)) == UINT32_C(0x0f00a400)) {
        byte_t immediate = (word >> 16) & UINT32_C(0x7f);
        // immh=0000 与 AdvSIMD 修改立即数类重叠，只消费本族合法范围。
        if (immediate >= 8 && immediate < 64) {
            byte_t element_size = immediate & UINT32_C(0x20) ? 4 :
                    immediate & UINT32_C(0x10) ? 2 : 1;
            bool upper = (word >> 30) & 1;
            bool is_unsigned = (word >> 29) & 1;
            *decoded = (struct aarch64_decoded) {
                .opcode = is_unsigned ?
                        (upper ? AARCH64_OP_ADVSIMD_USHLL2 :
                                AARCH64_OP_ADVSIMD_USHLL) :
                        (upper ? AARCH64_OP_ADVSIMD_SSHLL2 :
                                AARCH64_OP_ADVSIMD_SSHLL),
                .width = 128,
                .operands.advsimd_shift_long = {
                    .rd = word & 0x1f,
                    .rn = (word >> 5) & 0x1f,
                    .element_size = element_size,
                    .shift = immediate - element_size * 8,
                },
            };
            return true;
        }
    }

    if ((word & UINT32_C(0x9f80fc00)) == UINT32_C(0x0f000400)) {
        byte_t immediate = (word >> 16) & UINT32_C(0x7f);
        // immh=0000 属于修改立即数类；Q=0 不定义单个 64 位向量元素。
        if (immediate >= 8) {
            bool q = ((word >> 30) & 1) != 0;
            bool is_unsigned = ((word >> 29) & 1) != 0;
            byte_t element_size = immediate & UINT32_C(0x40) ? 8 :
                    immediate & UINT32_C(0x20) ? 4 :
                    immediate & UINT32_C(0x10) ? 2 : 1;
            if (!q && element_size == 8)
                return false;
            *decoded = (struct aarch64_decoded) {
                .opcode = is_unsigned ? AARCH64_OP_ADVSIMD_USHR :
                        AARCH64_OP_ADVSIMD_SSHR,
                .width = q ? 128 : 64,
                .operands.advsimd_shift_immediate = {
                    .rd = word & 0x1f,
                    .rn = (word >> 5) & 0x1f,
                    .element_size = element_size,
                    .shift = (byte_t) (element_size * 16 - immediate),
                },
            };
            return true;
        }
    }

    if ((word & UINT32_C(0xbf80fc00)) == UINT32_C(0x0f005400)) {
        byte_t immediate = (word >> 16) & UINT32_C(0x7f);
        // immh=0000 属于修改立即数类，只消费 SHL 的合法立即数范围。
        if (immediate >= 8) {
            bool q = ((word >> 30) & 1) != 0;
            byte_t element_size = immediate & UINT32_C(0x40) ? 8 :
                    immediate & UINT32_C(0x20) ? 4 :
                    immediate & UINT32_C(0x10) ? 2 : 1;
            if (!q && element_size == 8)
                return false;
            *decoded = (struct aarch64_decoded) {
                .opcode = AARCH64_OP_ADVSIMD_SHL,
                .width = q ? 128 : 64,
                .operands.advsimd_shift_immediate = {
                    .rd = word & 0x1f,
                    .rn = (word >> 5) & 0x1f,
                    .element_size = element_size,
                    .shift = (byte_t) (immediate -
                            element_size * 8),
                },
            };
            return true;
        }
    }

    if ((word & UINT32_C(0xff80fc00)) == UINT32_C(0x5f005400)) {
        byte_t immediate = (word >> 16) & UINT32_C(0x7f);
        // Advanced SIMD 标量 SHL 只定义 64 位 D 形式，immh[3] 必须为一。
        if ((immediate & UINT32_C(0x40)) == 0)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_SHL_SCALAR,
            .width = 64,
            .operands.advsimd_shift_immediate = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = 8,
                .shift = immediate & UINT32_C(0x3f),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xffc0fc00)) == UINT32_C(0x5f400400)) {
        byte_t immediate = (word >> 16) & UINT32_C(0x7f);
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_SSHR,
            .width = 64,
            .operands.advsimd_shift_immediate = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = 8,
                .shift = 128 - immediate,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xff80fc00)) == UINT32_C(0x7f000400)) {
        byte_t immediate = (word >> 16) & UINT32_C(0x7f);
        // Advanced SIMD 标量 USHR 只定义 64 位 D 形式。
        if ((immediate & UINT32_C(0x40)) == 0)
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_ADVSIMD_USHR_SCALAR,
            .width = 64,
            .operands.advsimd_shift_immediate = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = 8,
                .shift = 128 - immediate,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbf3ffc00)) == UINT32_C(0x0e212800)) {
        byte_t size = (word >> 22) & 3;
        if (size == 3)
            return false;
        bool upper = ((word >> 30) & 1) != 0;
        *decoded = (struct aarch64_decoded) {
            .opcode = upper ? AARCH64_OP_ADVSIMD_XTN2 :
                    AARCH64_OP_ADVSIMD_XTN,
            .width = upper ? 128 : 64,
            .operands.advsimd_narrow = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .source_element_size = (byte_t) (2U << size),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x9ff80c00)) == UINT32_C(0x0f000400)) {
        bool op = (word >> 29) & 1;
        byte_t cmode = (word >> 12) & UINT32_C(0xf);
        if (cmode == 15 && op && (word & (UINT32_C(1) << 30)) == 0)
            return false;
        byte_t imm8 = (byte_t) ((((word >> 16) & 7) << 5) |
                ((word >> 5) & UINT32_C(0x1f)));
        qword_t immediate;

        if (cmode < 8) {
            dword_t element = (dword_t) imm8 << ((cmode >> 1) * 8);
            immediate = replicate_element(element, 32, 64);
        } else if (cmode < 12) {
            word_t element = (word_t) ((dword_t) imm8 <<
                    (((cmode >> 1) & 1) * 8));
            immediate = replicate_element(element, 16, 64);
        } else if (cmode == 12) {
            dword_t element = ((dword_t) imm8 << 8) | UINT32_C(0xff);
            immediate = replicate_element(element, 32, 64);
        } else if (cmode == 13) {
            dword_t element = ((dword_t) imm8 << 16) | UINT32_C(0xffff);
            immediate = replicate_element(element, 32, 64);
        } else if (cmode == 15) {
            byte_t width = op ? 64 : 32;
            immediate = replicate_element(expand_fp_immediate(imm8, width), width, 64);
        } else if (!op) {
            immediate = replicate_element(imm8, 8, 64);
        } else {
            immediate = 0;
            for (byte_t byte = 0; byte < 8; byte++) {
                if (imm8 & (UINT32_C(1) << byte))
                    immediate |= UINT64_C(0xff) << (byte * 8);
            }
        }

        enum aarch64_opcode opcode;
        // 1110/op=1 是字节掩码 MOVI，1101 则仍属于 MSL MOVI/MVNI。
        if (cmode >= 14) {
            opcode = AARCH64_OP_ADVSIMD_MOVI;
        } else if ((cmode & 1) == 0 || cmode == 13) {
            opcode = op ? AARCH64_OP_ADVSIMD_MVNI :
                    AARCH64_OP_ADVSIMD_MOVI;
        } else {
            opcode = op ? AARCH64_OP_ADVSIMD_BIC_IMMEDIATE :
                    AARCH64_OP_ADVSIMD_ORR_IMMEDIATE;
        }
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = (word >> 30) & 1 ? 128 : 64,
            .operands.advsimd_immediate = {
                .rd = word & 0x1f,
                .immediate = immediate,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f000000)) == UINT32_C(0x11000000)) {
        bool is_64 = word >> 31;
        bool subtract = (word >> 30) & 1;
        bool set_flags = (word >> 29) & 1;
        qword_t immediate = (word >> 10) & UINT32_C(0xfff);
        if ((word >> 22) & 1)
            immediate <<= 12;

        enum aarch64_opcode opcode;
        if (subtract)
            opcode = set_flags ? AARCH64_OP_SUBS_IMMEDIATE : AARCH64_OP_SUB_IMMEDIATE;
        else
            opcode = set_flags ? AARCH64_OP_ADDS_IMMEDIATE : AARCH64_OP_ADD_IMMEDIATE;

        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = is_64 ? 64 : 32,
            .operands.add_sub_immediate = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .immediate = immediate,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f200000)) == UINT32_C(0x0b000000)) {
        bool is_64 = word >> 31;
        bool subtract = (word >> 30) & 1;
        bool set_flags = (word >> 29) & 1;
        byte_t shift_type = (word >> 22) & 3;
        byte_t shift = (word >> 10) & UINT32_C(0x3f);
        if (shift_type == AARCH64_SHIFT_ROR || (!is_64 && shift >= 32))
            return false;

        enum aarch64_opcode opcode;
        if (subtract)
            opcode = set_flags ? AARCH64_OP_SUBS_SHIFTED_REGISTER :
                    AARCH64_OP_SUB_SHIFTED_REGISTER;
        else
            opcode = set_flags ? AARCH64_OP_ADDS_SHIFTED_REGISTER :
                    AARCH64_OP_ADD_SHIFTED_REGISTER;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = is_64 ? 64 : 32,
            .operands.add_sub_shifted = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .shift_type = (enum aarch64_shift_type) shift_type,
                .shift = shift,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1fe00000)) == UINT32_C(0x0b200000)) {
        byte_t operation = (word >> 29) & 3;
        byte_t shift = (word >> 10) & 7;
        if (shift > 4)
            return false;
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_ADD_EXTENDED_REGISTER,
            AARCH64_OP_ADDS_EXTENDED_REGISTER,
            AARCH64_OP_SUB_EXTENDED_REGISTER,
            AARCH64_OP_SUBS_EXTENDED_REGISTER,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation],
            .width = (word >> 31) ? 64 : 32,
            .operands.add_sub_extended = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .extend_type = (enum aarch64_extend_type)
                        ((word >> 13) & 7),
                .shift = shift,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1fe0fc00)) == UINT32_C(0x1a000000)) {
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_ADC,
            AARCH64_OP_ADCS,
            AARCH64_OP_SBC,
            AARCH64_OP_SBCS,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[(word >> 29) & 3],
            .width = (word >> 31) ? 64 : 32,
            .operands.data_processing_2source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f000000)) == UINT32_C(0x0a000000)) {
        bool is_64 = word >> 31;
        byte_t operation = (word >> 29) & 3;
        byte_t shift_type = (word >> 22) & 3;
        byte_t shift = (word >> 10) & UINT32_C(0x3f);
        if (!is_64 && shift >= 32)
            return false;
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_AND_SHIFTED_REGISTER,
            AARCH64_OP_ORR_SHIFTED_REGISTER,
            AARCH64_OP_EOR_SHIFTED_REGISTER,
            AARCH64_OP_ANDS_SHIFTED_REGISTER,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation],
            .width = is_64 ? 64 : 32,
            .operands.logical_shifted = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .shift_type = (enum aarch64_shift_type) shift_type,
                .shift = shift,
                .invert = (word >> 21) & 1,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f800000)) == UINT32_C(0x12000000)) {
        bool is_64 = word >> 31;
        byte_t operation = (word >> 29) & 3;
        struct aarch64_bit_masks masks;
        if (!decode_bit_masks((word >> 22) & 1,
                (word >> 10) & UINT32_C(0x3f),
                (word >> 16) & UINT32_C(0x3f),
                is_64 ? 64 : 32, true, &masks))
            return false;
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_AND_IMMEDIATE,
            AARCH64_OP_ORR_IMMEDIATE,
            AARCH64_OP_EOR_IMMEDIATE,
            AARCH64_OP_ANDS_IMMEDIATE,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation],
            .width = is_64 ? 64 : 32,
            .operands.logical_immediate = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .immediate = masks.write,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f800000)) == UINT32_C(0x13000000)) {
        bool is_64 = word >> 31;
        bool n = (word >> 22) & 1;
        byte_t operation = (word >> 29) & 3;
        byte_t immr = (word >> 16) & UINT32_C(0x3f);
        byte_t imms = (word >> 10) & UINT32_C(0x3f);
        if (operation == 3 || n != is_64 ||
                (!is_64 && ((immr | imms) & UINT32_C(0x20))))
            return false;

        struct aarch64_bit_masks masks;
        if (!decode_bit_masks(n, imms, immr, is_64 ? 64 : 32,
                false, &masks))
            return false;
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_SBFM,
            AARCH64_OP_BFM,
            AARCH64_OP_UBFM,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation],
            .width = is_64 ? 64 : 32,
            .operands.bitfield_move = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .immr = immr,
                .imms = imms,
                .write_mask = masks.write,
                .top_mask = masks.top,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x7fa00000)) == UINT32_C(0x13800000)) {
        bool is_64 = word >> 31;
        bool n = (word >> 22) & 1;
        byte_t lsb = (word >> 10) & UINT32_C(0x3f);
        if (n != is_64 || (!is_64 && lsb >= 32))
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_EXTR,
            .width = is_64 ? 64 : 32,
            .operands.extract = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .lsb = lsb,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f800000)) == UINT32_C(0x12800000)) {
        bool is_64 = word >> 31;
        byte_t operation = (word >> 29) & 3;
        byte_t halfword = (word >> 21) & 3;
        if (operation == 1 || (!is_64 && halfword >= 2))
            return false;

        enum aarch64_opcode opcode = AARCH64_OP_MOVN;
        if (operation == 2)
            opcode = AARCH64_OP_MOVZ;
        else if (operation == 3)
            opcode = AARCH64_OP_MOVK;

        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = is_64 ? 64 : 32,
            .operands.move_wide = {
                .rd = word & 0x1f,
                .shift = halfword * 16,
                .immediate = (word >> 5) & UINT32_C(0xffff),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x1f000000)) == UINT32_C(0x10000000)) {
        dword_t immediate = (((word >> 5) & UINT32_C(0x7ffff)) << 2) |
                ((word >> 29) & 3);
        bool page_relative = word >> 31;
        int64_t displacement = sign_extend(immediate, 21);
        if (page_relative)
            displacement *= INT64_C(4096);
        *decoded = (struct aarch64_decoded) {
            .opcode = page_relative ? AARCH64_OP_ADRP : AARCH64_OP_ADR,
            .width = 64,
            .operands.pc_relative = {
                .rd = word & 0x1f,
                .displacement = displacement,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3fe00410)) == UINT32_C(0x3a400000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 30) & 1 ?
                    AARCH64_OP_CCMP : AARCH64_OP_CCMN,
            .width = (word >> 31) ? 64 : 32,
            .operands.conditional_compare = {
                .rn = (word >> 5) & 0x1f,
                .operand = (word >> 16) & 0x1f,
                .condition = (word >> 12) & 0xf,
                .nzcv = word & 0xf,
                .immediate = ((word >> 11) & 1) != 0,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3fe00800)) == UINT32_C(0x1a800000)) {
        byte_t operation = (byte_t) ((((word >> 30) & 1) << 1) |
                ((word >> 10) & 1));
        static const enum aarch64_opcode opcodes[] = {
            AARCH64_OP_CSEL,
            AARCH64_OP_CSINC,
            AARCH64_OP_CSINV,
            AARCH64_OP_CSNEG,
        };
        *decoded = (struct aarch64_decoded) {
            .opcode = opcodes[operation],
            .width = (word >> 31) ? 64 : 32,
            .operands.conditional_select = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .condition = (word >> 12) & 0xf,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x7fff0000)) == UINT32_C(0x5ac00000)) {
        bool is_64 = word >> 31;
        byte_t operation = (word >> 10) & UINT32_C(0x3f);
        enum aarch64_opcode opcode;
        switch (operation) {
            case 0:
                opcode = AARCH64_OP_RBIT;
                break;
            case 1:
                opcode = AARCH64_OP_REV16;
                break;
            case 2:
                opcode = AARCH64_OP_REV32;
                break;
            case 3:
                if (!is_64)
                    return false;
                opcode = AARCH64_OP_REV64;
                break;
            case 4:
                opcode = AARCH64_OP_CLZ;
                break;
            case 5:
                opcode = AARCH64_OP_CLS;
                break;
            default:
                return false;
        }
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = is_64 ? 64 : 32,
            .operands.data_processing_1source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
            },
        };
        return true;
    }

    dword_t data_processing_2source = word & UINT32_C(0x7fe0fc00);
    if (data_processing_2source == UINT32_C(0x1ac00800) ||
            data_processing_2source == UINT32_C(0x1ac00c00) ||
            data_processing_2source == UINT32_C(0x1ac02000) ||
            data_processing_2source == UINT32_C(0x1ac02400) ||
            data_processing_2source == UINT32_C(0x1ac02800) ||
            data_processing_2source == UINT32_C(0x1ac02c00)) {
        enum aarch64_opcode opcode;
        switch ((word >> 10) & UINT32_C(0x3f)) {
            case 2:
                opcode = AARCH64_OP_UDIV;
                break;
            case 3:
                opcode = AARCH64_OP_SDIV;
                break;
            case 8:
                opcode = AARCH64_OP_LSLV;
                break;
            case 9:
                opcode = AARCH64_OP_LSRV;
                break;
            case 10:
                opcode = AARCH64_OP_ASRV;
                break;
            default:
                opcode = AARCH64_OP_RORV;
                break;
        }
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = (word >> 31) ? 64 : 32,
            .operands.data_processing_2source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x7fe00000)) == UINT32_C(0x1b000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 15) & 1 ? AARCH64_OP_MSUB : AARCH64_OP_MADD,
            .width = (word >> 31) ? 64 : 32,
            .operands.data_processing_3source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .ra = (word >> 10) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xff600000)) == UINT32_C(0x9b200000)) {
        bool unsigned_multiply = (word >> 23) & 1;
        bool subtract = (word >> 15) & 1;
        enum aarch64_opcode opcode;
        if (unsigned_multiply)
            opcode = subtract ? AARCH64_OP_UMSUBL : AARCH64_OP_UMADDL;
        else
            opcode = subtract ? AARCH64_OP_SMSUBL : AARCH64_OP_SMADDL;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = 64,
            .operands.data_processing_3source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .ra = (word >> 10) & 0x1f,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xff60fc00)) == UINT32_C(0x9b407c00)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 23) & 1 ? AARCH64_OP_UMULH :
                    AARCH64_OP_SMULH,
            .width = 64,
            .operands.data_processing_3source = {
                .rd = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .ra = 31,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x7c000000)) == UINT32_C(0x14000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 31) ? AARCH64_OP_BL : AARCH64_OP_B,
            .width = 64,
            .operands.branch_immediate.displacement =
                sign_extend_branch(word & UINT32_C(0x03ffffff), 26),
        };
        return true;
    }

    if ((word & UINT32_C(0xff000000)) == UINT32_C(0x58000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_LOAD_LITERAL,
            .width = 64,
            .operands.load_literal = {
                .rt = word & 0x1f,
                .displacement = sign_extend_branch(
                        (word >> 5) & UINT32_C(0x7ffff), 19),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xff000010)) == UINT32_C(0x54000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_B_CONDITIONAL,
            .width = 64,
            .operands.conditional_branch = {
                .displacement = sign_extend_branch(
                        (word >> 5) & UINT32_C(0x7ffff), 19),
                .condition = word & 0xf,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x7e000000)) == UINT32_C(0x34000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 24) & 1 ? AARCH64_OP_CBNZ : AARCH64_OP_CBZ,
            .width = (word >> 31) ? 64 : 32,
            .operands.compare_branch = {
                .rt = word & 0x1f,
                .displacement = sign_extend_branch(
                        (word >> 5) & UINT32_C(0x7ffff), 19),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x7e000000)) == UINT32_C(0x36000000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = (word >> 24) & 1 ? AARCH64_OP_TBNZ : AARCH64_OP_TBZ,
            .width = (word >> 31) ? 64 : 32,
            .operands.test_branch = {
                .rt = word & 0x1f,
                .bit = (byte_t) (((word >> 31) << 5) |
                        ((word >> 19) & 0x1f)),
                .displacement = sign_extend_branch(
                        (word >> 5) & UINT32_C(0x3fff), 14),
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbfa07c00)) == UINT32_C(0x08207c00)) {
        byte_t rs = (word >> 16) & 0x1f;
        byte_t rt = word & 0x1f;
        // 寄存器对只编码首个偶数寄存器，30 的后继 31 表示零寄存器。
        if ((rs & 1) != 0 || (rt & 1) != 0)
            return false;
        bool acquire = ((word >> 22) & 1) != 0;
        bool release = ((word >> 15) & 1) != 0;
        enum aarch64_opcode opcode;
        if (acquire)
            opcode = release ? AARCH64_OP_CASPAL : AARCH64_OP_CASPA;
        else
            opcode = release ? AARCH64_OP_CASPL : AARCH64_OP_CASP;
        byte_t width = (word >> 30) & 1 ? 64 : 32;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = width,
            .operands.compare_swap_pair = {
                .rs = rs,
                .rs2 = rs + 1,
                .rt = rt,
                .rt2 = rt + 1,
                .rn = (word >> 5) & 0x1f,
                .size = width / 8,
            },
        };
        return true;
    }

    dword_t exclusive_pair_load = word & UINT32_C(0xbfff8000);
    if (exclusive_pair_load == UINT32_C(0x887f0000) ||
            exclusive_pair_load == UINT32_C(0x887f8000)) {
        byte_t rt = word & 0x1f;
        byte_t rt2 = (word >> 10) & 0x1f;
        // 架构把两个目标寄存器重叠定义为受约束的不可预测行为；
        // 解释器固定选择 UNDEFINED，避免产生依赖实现的部分写回。
        if (rt == rt2)
            return false;
        byte_t width = (word >> 30) & 1 ? 64 : 32;
        *decoded = (struct aarch64_decoded) {
            .opcode = exclusive_pair_load == UINT32_C(0x887f8000) ?
                    AARCH64_OP_LDAXP : AARCH64_OP_LDXP,
            .width = width,
            .operands.exclusive = {
                .rs = 31,
                .rt = rt,
                .rt2 = rt2,
                .rn = (word >> 5) & 0x1f,
                .size = width / 8,
            },
        };
        return true;
    }

    dword_t exclusive_pair_store = word & UINT32_C(0xbfe08000);
    if (exclusive_pair_store == UINT32_C(0x88200000) ||
            exclusive_pair_store == UINT32_C(0x88208000)) {
        byte_t rs = (word >> 16) & 0x1f;
        byte_t rt = word & 0x1f;
        byte_t rt2 = (word >> 10) & 0x1f;
        byte_t rn = (word >> 5) & 0x1f;
        if (rs == rt || rs == rt2 || (rn != 31 && rs == rn))
            return false;
        byte_t width = (word >> 30) & 1 ? 64 : 32;
        *decoded = (struct aarch64_decoded) {
            .opcode = exclusive_pair_store == UINT32_C(0x88208000) ?
                    AARCH64_OP_STLXP : AARCH64_OP_STXP,
            .width = width,
            .operands.exclusive = {
                .rs = rs,
                .rt = rt,
                .rt2 = rt2,
                .rn = rn,
                .size = width / 8,
            },
        };
        return true;
    }

    dword_t ordered_access = word & UINT32_C(0x3ffffc00);
    if (ordered_access == UINT32_C(0x08dffc00) ||
            ordered_access == UINT32_C(0x089ffc00)) {
        byte_t size_shift = word >> 30;
        *decoded = (struct aarch64_decoded) {
            .opcode = ordered_access == UINT32_C(0x08dffc00) ?
                    AARCH64_OP_LDAR : AARCH64_OP_STLR,
            .width = size_shift == 3 ? 64 : 32,
            .operands.exclusive = {
                .rs = 31,
                .rt = word & 0x1f,
                .rt2 = 31,
                .rn = (word >> 5) & 0x1f,
                .size = (byte_t) (1U << size_shift),
            },
        };
        return true;
    }

    dword_t exclusive_load = word & UINT32_C(0x3ffffc00);
    if (exclusive_load == UINT32_C(0x085f7c00) ||
            exclusive_load == UINT32_C(0x085ffc00)) {
        byte_t size_shift = word >> 30;
        *decoded = (struct aarch64_decoded) {
            .opcode = exclusive_load == UINT32_C(0x085ffc00) ?
                    AARCH64_OP_LDAXR : AARCH64_OP_LDXR,
            .width = size_shift == 3 ? 64 : 32,
            .operands.exclusive = {
                .rs = 31,
                .rt = word & 0x1f,
                .rt2 = 31,
                .rn = (word >> 5) & 0x1f,
                .size = (byte_t) (1U << size_shift),
            },
        };
        return true;
    }

    dword_t exclusive_store = word & UINT32_C(0x3fe0fc00);
    if (exclusive_store == UINT32_C(0x08007c00) ||
            exclusive_store == UINT32_C(0x0800fc00)) {
        byte_t rs = (word >> 16) & 0x1f;
        byte_t rt = word & 0x1f;
        byte_t rn = (word >> 5) & 0x1f;
        if (rs == rt || (rn != 31 && rs == rn))
            return false;
        byte_t size_shift = word >> 30;
        *decoded = (struct aarch64_decoded) {
            .opcode = exclusive_store == UINT32_C(0x0800fc00) ?
                    AARCH64_OP_STLXR : AARCH64_OP_STXR,
            .width = size_shift == 3 ? 64 : 32,
            .operands.exclusive = {
                .rs = rs,
                .rt = rt,
                .rt2 = 31,
                .rn = rn,
                .size = (byte_t) (1U << size_shift),
            },
        };
        return true;
    }

    dword_t structure_form = word & UINT32_C(0xbf60f000);
    enum aarch64_opcode structure_op;
    switch (structure_form) {
        case UINT32_C(0x0c008000): structure_op = AARCH64_OP_STORE_SIMD_MULTIPLE_2; break;
        case UINT32_C(0x0c408000): structure_op = AARCH64_OP_LOAD_SIMD_MULTIPLE_2; break;
        case UINT32_C(0x0c404000): structure_op = AARCH64_OP_LOAD_SIMD_MULTIPLE_3; break;
        case UINT32_C(0x0c400000): structure_op = AARCH64_OP_LOAD_SIMD_MULTIPLE_4; break;
        default: structure_op = AARCH64_OP_COUNT; break;
    }
    if (structure_op != AARCH64_OP_COUNT) {
        bool quadword = ((word >> 30) & 1) != 0;
        byte_t size_shift = (word >> 10) & 3;
        bool post_index = ((word >> 23) & 1) != 0;
        byte_t rm = (word >> 16) & 31;
        if ((!quadword && size_shift == 3) || (!post_index && rm != 0))
            return false;
        // 结构数 4、3、2 分别编码为 opcode<3:2> 的 00、01、10。
        byte_t structures = 4 - ((word >> 14) & 3);
        *decoded = (struct aarch64_decoded) {
            .opcode = structure_op,
            .width = quadword ? 128 : 64,
            .operands.advsimd_multiple = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = (byte_t) (1U << size_shift),
                .structure_count = structures,
                .post_index = post_index,
                .rm = rm,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xbffff000)) == UINT32_C(0x0d40c000)) {
        byte_t size_shift = (word >> 10) & 3;
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_LOAD_SIMD_REPLICATE_1,
            .width = ((word >> 30) & 1) != 0 ? 128 : 64,
            .operands.advsimd_multiple = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = (byte_t) (1U << size_shift),
            },
        };
        return true;
    }

    byte_t element_size;
    byte_t element_index;
    byte_t q = (word >> 30) & 1;
    byte_t s = (word >> 12) & 1;
    byte_t size = (word >> 10) & 3;
    bool load_single_lane = ((word >> 22) & 1) != 0;
    // 单结构 lane 的加载与存储只由 L 位区分，共用同一合法排列。
    dword_t normalized_single_lane = word | UINT32_C(0x00400000);
    if ((normalized_single_lane & UINT32_C(0xbfffe000)) ==
            UINT32_C(0x0d400000)) {
        element_size = 1;
        element_index = (byte_t) ((q << 3) | (s << 2) | size);
    } else if ((normalized_single_lane & UINT32_C(0xbfffe400)) ==
            UINT32_C(0x0d404000)) {
        element_size = 2;
        element_index = (byte_t) ((q << 2) | (s << 1) | (size >> 1));
    } else if ((normalized_single_lane & UINT32_C(0xbfffec00)) ==
            UINT32_C(0x0d408000)) {
        element_size = 4;
        element_index = (byte_t) ((q << 1) | s);
    } else if ((normalized_single_lane & UINT32_C(0xbffffc00)) ==
            UINT32_C(0x0d408400)) {
        element_size = 8;
        element_index = q;
    } else {
        element_size = 0;
        element_index = 0;
    }
    if (element_size != 0) {
        *decoded = (struct aarch64_decoded) {
            .opcode = load_single_lane ?
                    AARCH64_OP_LOAD_SIMD_SINGLE_LANE :
                    AARCH64_OP_STORE_SIMD_SINGLE_LANE,
            .width = 128,
            .operands.advsimd_single_lane = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .element_size = element_size,
                .element_index = element_index,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3e000000)) == UINT32_C(0x2c000000)) {
        byte_t operation = word >> 30;
        if (operation == 3)
            return false;
        byte_t mode = (word >> 23) & 3;
        bool load = (word >> 22) & 1;
        byte_t rt = word & 0x1f;
        byte_t rt2 = (word >> 10) & 0x1f;
        if (load && rt == rt2)
            return false;

        byte_t size = (byte_t) (1U << (operation + 2));
        enum aarch64_address_mode address_mode = AARCH64_ADDRESS_OFFSET;
        if (mode == 1)
            address_mode = AARCH64_ADDRESS_POST_INDEX;
        else if (mode == 3)
            address_mode = AARCH64_ADDRESS_PRE_INDEX;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_SIMD_PAIR :
                    AARCH64_OP_STORE_SIMD_PAIR,
            .width = (byte_t) (size * 8),
            .operands.load_store_pair = {
                .rt = rt,
                .rt2 = rt2,
                .rn = (word >> 5) & 0x1f,
                .offset = sign_extend((word >> 15) &
                        UINT32_C(0x7f), 7) * (int64_t) size,
                .address_mode = address_mode,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3a000000)) == UINT32_C(0x28000000)) {
        byte_t operation = word >> 30;
        bool vector = (word >> 26) & 1;
        byte_t mode = (word >> 23) & 3;
        bool load = (word >> 22) & 1;
        bool signed_load = operation == 1;
        if (vector || operation == 3 || mode == 0 ||
                (signed_load && !load))
            return false;

        byte_t rt = word & 0x1f;
        byte_t rt2 = (word >> 10) & 0x1f;
        byte_t rn = (word >> 5) & 0x1f;
        bool writeback = mode != 2;
        // 这些重叠形式由架构留给实现选择，本解释器统一拒绝。
        if ((load && rt == rt2) || (writeback && rn != 31 &&
                (rn == rt || rn == rt2)))
            return false;

        byte_t size = operation == 2 ? 8 : 4;
        enum aarch64_address_mode address_mode = AARCH64_ADDRESS_OFFSET;
        if (mode == 1)
            address_mode = AARCH64_ADDRESS_POST_INDEX;
        else if (mode == 3)
            address_mode = AARCH64_ADDRESS_PRE_INDEX;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_PAIR : AARCH64_OP_STORE_PAIR,
            .width = signed_load ? 64 : (byte_t) (size * 8),
            .operands.load_store_pair = {
                .rt = rt,
                .rt2 = rt2,
                .rn = rn,
                .offset = sign_extend((word >> 15) &
                        UINT32_C(0x7f), 7) * (int64_t) size,
                .address_mode = address_mode,
                .signed_load = signed_load,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3f200000)) == UINT32_C(0x3c000000)) {
        byte_t size_field = word >> 30;
        byte_t operation = (word >> 22) & 3;
        byte_t mode = (word >> 10) & 3;
        bool load;
        byte_t size;
        if (mode == 2 || !decode_simd_transfer(
                size_field, operation, &load, &size))
            return false;

        enum aarch64_address_mode address_mode = AARCH64_ADDRESS_OFFSET;
        if (mode == 1)
            address_mode = AARCH64_ADDRESS_POST_INDEX;
        else if (mode == 3)
            address_mode = AARCH64_ADDRESS_PRE_INDEX;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_SIMD_IMM9 :
                    AARCH64_OP_STORE_SIMD_IMM9,
            .width = (byte_t) (size * 8),
            .operands.load_store = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .size = size,
                .offset = sign_extend((word >> 12) &
                        UINT32_C(0x1ff), 9),
                .address_mode = address_mode,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3f000000)) == UINT32_C(0x3d000000)) {
        byte_t size_field = word >> 30;
        byte_t operation = (word >> 22) & 3;
        bool load;
        byte_t size;
        if (!decode_simd_transfer(size_field, operation, &load, &size))
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_SIMD_IMM12 :
                    AARCH64_OP_STORE_SIMD_IMM12,
            .width = (byte_t) (size * 8),
            .operands.load_store = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .size = size,
                .offset = (int64_t) (((word >> 10) &
                        UINT32_C(0xfff)) * (dword_t) size),
                .address_mode = AARCH64_ADDRESS_OFFSET,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3f200c00)) == UINT32_C(0x3c200800)) {
        byte_t size_field = word >> 30;
        byte_t operation = (word >> 22) & 3;
        byte_t extend_type = (word >> 13) & 7;
        bool load;
        byte_t size;
        if ((extend_type & 2) == 0 || !decode_simd_transfer(
                size_field, operation, &load, &size))
            return false;
        byte_t size_shift = size == 16 ? 4 : size_field;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_SIMD_REGISTER_OFFSET :
                    AARCH64_OP_STORE_SIMD_REGISTER_OFFSET,
            .width = (byte_t) (size * 8),
            .operands.load_store = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .size = size,
                .extend_type = (enum aarch64_extend_type) extend_type,
                .shift = (word >> 12) & 1 ? size_shift : 0,
                .address_mode = AARCH64_ADDRESS_OFFSET,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3f200c00)) == UINT32_C(0x38200800)) {
        byte_t operation = (word >> 22) & 3;
        byte_t size_shift = word >> 30;
        byte_t size = (byte_t) (1 << size_shift);
        byte_t extend_type = (word >> 13) & 7;
        bool load;
        bool signed_load;
        byte_t register_width;
        if ((extend_type & 2) == 0 || !decode_scalar_transfer(
                size, operation, &load, &signed_load, &register_width))
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_REGISTER_OFFSET :
                    AARCH64_OP_STORE_REGISTER_OFFSET,
            .width = register_width,
            .operands.load_store = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .rm = (word >> 16) & 0x1f,
                .size = size,
                .extend_type = (enum aarch64_extend_type) extend_type,
                .shift = (word >> 12) & 1 ? size_shift : 0,
                .address_mode = AARCH64_ADDRESS_OFFSET,
                .signed_load = signed_load,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3b200000)) == UINT32_C(0x38000000)) {
        byte_t operation = (word >> 22) & 3;
        bool vector = (word >> 26) & 1;
        byte_t mode = (word >> 10) & 3;
        byte_t size_shift = word >> 30;
        byte_t size = (byte_t) (1 << size_shift);
        bool load;
        bool signed_load;
        byte_t register_width;
        if (vector || !decode_scalar_transfer(size, operation,
                &load, &signed_load, &register_width))
            return false;
        byte_t rn = (word >> 5) & 0x1f;
        byte_t rt = word & 0x1f;
        // 写回与数据寄存器重叠时，架构不保证可移植的执行结果。
        if ((mode == 1 || mode == 3) && rn == rt && rn != 31)
            return false;

        enum aarch64_address_mode address_mode = AARCH64_ADDRESS_OFFSET;
        if (mode == 1)
            address_mode = AARCH64_ADDRESS_POST_INDEX;
        else if (mode == 3)
            address_mode = AARCH64_ADDRESS_PRE_INDEX;
        enum aarch64_opcode opcode;
        if (mode == 2)
            opcode = load ? AARCH64_OP_LOAD_UNPRIVILEGED :
                    AARCH64_OP_STORE_UNPRIVILEGED;
        else
            opcode = load ? AARCH64_OP_LOAD_IMM9 : AARCH64_OP_STORE_IMM9;
        *decoded = (struct aarch64_decoded) {
            .opcode = opcode,
            .width = register_width,
            .operands.load_store = {
                .rt = rt,
                .rn = rn,
                .size = size,
                .offset = sign_extend((word >> 12) & UINT32_C(0x1ff), 9),
                .address_mode = address_mode,
                .signed_load = signed_load,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0xffc00000)) == UINT32_C(0xf9800000)) {
        *decoded = (struct aarch64_decoded) {
            .opcode = AARCH64_OP_PRFM_IMM12,
            .operands.prefetch = {
                .prfop = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .offset = (qword_t) ((word >> 10) &
                        UINT32_C(0xfff)) << 3,
            },
        };
        return true;
    }

    if ((word & UINT32_C(0x3b000000)) == UINT32_C(0x39000000)) {
        byte_t operation = (word >> 22) & 3;
        bool vector = (word >> 26) & 1;
        byte_t size_shift = word >> 30;
        byte_t size = (byte_t) (1 << size_shift);
        bool load;
        bool signed_load;
        byte_t register_width;
        if (vector || !decode_scalar_transfer(size, operation,
                &load, &signed_load, &register_width))
            return false;
        *decoded = (struct aarch64_decoded) {
            .opcode = load ? AARCH64_OP_LOAD_IMM12 : AARCH64_OP_STORE_IMM12,
            .width = register_width,
            .operands.load_store = {
                .rt = word & 0x1f,
                .rn = (word >> 5) & 0x1f,
                .size = size,
                .offset = (int64_t) ((qword_t) ((word >> 10) &
                        UINT32_C(0xfff)) << size_shift),
                .address_mode = AARCH64_ADDRESS_OFFSET,
                .signed_load = signed_load,
            },
        };
        return true;
    }

    dword_t branch_register = word & UINT32_C(0xfffffc1f);
    enum aarch64_opcode opcode;
    if (branch_register == UINT32_C(0xd61f0000))
        opcode = AARCH64_OP_BR;
    else if (branch_register == UINT32_C(0xd63f0000))
        opcode = AARCH64_OP_BLR;
    else if (branch_register == UINT32_C(0xd65f0000))
        opcode = AARCH64_OP_RET;
    else
        return false;

    byte_t rn = (word >> 5) & 0x1f;
    if (rn == 31)
        return false;
    *decoded = (struct aarch64_decoded) {
        .opcode = opcode,
        .width = 64,
        .operands.branch_register.rn = rn,
    };
    return true;
}
