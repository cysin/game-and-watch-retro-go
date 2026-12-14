/* Auto-generated EA-folded C68K-TCM opcode handlers (384 handlers for 0-wait ITCM) */
OP(illegal) { SWAP_SP()
	EXCEPTION(C68K_ILLEGAL_INSTRUCTION_EX)
	RET(34) }
OP(1010) { SWAP_SP()
	EXCEPTION(C68K_1010_EX)
	RET(34) }
OP(1111) { SWAP_SP()
	EXCEPTION(C68K_1111_EX)
	RET(34) }
OP(abcd_8_mm) { ABCD(M, PD,  PD) }
OP(abcd_8_mm_ax7) { ABCD(M, PD7, PD) }
OP(abcd_8_mm_axy7) { ABCD(M, PD7, PD7) }
OP(abcd_8_mm_ay7) { ABCD(M, PD,  PD7) }
OP(abcd_8_rr) { ABCD(D, D,   D) }
OP(add_16_er_a) { ADD_ER(16, A) }
OP(add_16_er_d) { ADD_ER(16, D) }
OP(add_16_er_m) { ADD_ER(16, M) }
OP(add_16_re_m) { ADD_RE(16, M) }
OP(add_32_er_a) { ADD_ER_RI32(A) }
OP(add_32_er_d) { ADD_ER_RI32(D) }
OP(add_32_er_m) { ADD_ER(32, M) }
OP(add_32_re_m) { ADD_RE(32, M) }
OP(add_8_er_d) { ADD_ER(8, D) }
OP(add_8_er_m) { ADD_ER(8, M) }
OP(add_8_re_m) { ADD_RE(8, M) }
OP(adda_16_a) { ADDA(16, A) }
OP(adda_16_d) { ADDA(16, D) }
OP(adda_16_m) { ADDA(16, M) }
OP(adda_32_a) { ADDA_RI32(A) }
OP(adda_32_d) { ADDA_RI32(D) }
OP(adda_32_m) { ADDA(32, M) }
OP(addi_16_d) { ADDI(16, D, D) }
OP(addi_16_m) { ADDI(16, M, M) }
OP(addi_32_d) { ADDI(32, D, D) }
OP(addi_32_m) { ADDI(32, M, M) }
OP(addi_8_d) { ADDI(8, D, D) }
OP(addi_8_m) { ADDI(8, M, M) }
OP(addq_16_a) { ADDQ_A(16) }
OP(addq_16_d) { ADDQ(16, D, D) }
OP(addq_16_m) { ADDQ(16, M, M) }
OP(addq_32_a) { ADDQ_A(32) }
OP(addq_32_d) { ADDQ(32, D, D) }
OP(addq_32_m) { ADDQ(32, M, M) }
OP(addq_8_d) { ADDQ(8, D, D) }
OP(addq_8_m) { ADDQ(8, M, M) }
OP(addx_16_mm) { ADDX(16, M, PD, PD) }
OP(addx_16_rr) { ADDX(16, D, D, D) }
OP(addx_32_mm) { ADDX(32, M, PD, PD) }
OP(addx_32_rr) { ADDX(32, D, D, D) }
OP(addx_8_mm) { ADDX(8,  M, PD, PD) }
OP(addx_8_mm_ax7) { ADDX(8,  M, PD7, PD) }
OP(addx_8_mm_axy7) { ADDX(8,  M, PD7, PD7) }
OP(addx_8_mm_ay7) { ADDX(8,  M, PD, PD7) }
OP(addx_8_rr) { ADDX(8,  D, D, D) }
OP(and_16_er_d) { AND_ER(16, D) }
OP(and_16_er_m) { AND_ER(16, M) }
OP(and_16_re_m) { AND_RE(16, M) }
OP(and_32_er_d) { AND_ER_RI32(D) }
OP(and_32_er_m) { AND_ER(32, M) }
OP(and_32_re_m) { AND_RE(32, M) }
OP(and_8_er_d) { AND_ER(8, D) }
OP(and_8_er_m) { AND_ER(8, M) }
OP(and_8_re_m) { AND_RE(8, M) }
OP(andi_16_d) { ANDI(16, D, D) }
OP(andi_16_m) { ANDI(16, M, M) }
OP(andi_16_toc) { LOGOP_TOC(&=) }
OP(andi_16_tos) { LOGOP_TOS(&=) }
OP(andi_32_d) { ANDI(32, D, D) }
OP(andi_32_m) { ANDI(32, M, M) }
OP(andi_8_d) { ANDI(8, D, D) }
OP(andi_8_m) { ANDI(8, M, M) }
OP(asl_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_X = CPU->flag_C = src >> 7;
	res = src << 1;
	CPU->flag_V = (src ^ res) >> 8;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(asl_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 16)
		{
			CPU->flag_X = CPU->flag_C = (src << sft) >> 8;
			res = (src << sft) & 0xffff;
			CPU->flag_N = res >> 8;
			CPU->flag_Z = res;
			WRITE_REG_16(DY, res);
			CPU->flag_V = 0;
			{
				UINT32 msk = (((INT32)0x80000000) >> (sft + 16)) & 0xffff;
				src &= msk;
				if ((src) && (src != msk)) CPU->flag_V = C68K_SR_V;
			}
			RET(6)
		}

		if (sft == 65536) CPU->flag_C = src << C68K_SR_C_SFT;
		else CPU->flag_C = 0;
		CPU->flag_X = CPU->flag_C;
		CPU->flag_V = (src) ? C68K_SR_V : 0;
		WRITE_REG_16(DY, 0);
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(asl_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	CPU->flag_X = CPU->flag_C = src >> (8 - sft);
	res = src << sft;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_REG_16(DY, res);
	CPU->flag_V = 0;
	{
		UINT32 msk = (((INT32)0x80000000) >> (sft + 16)) & 0xffff;
		src &= msk;
		if ((src) && (src != msk)) CPU->flag_V = C68K_SR_V;
	}
	RET(6) }
OP(asl_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 32)
		{
			CPU->flag_X = CPU->flag_C = (src >> (32 - sft)) << C68K_SR_C_SFT;
			res = src << sft;
			CPU->flag_N = res >> 24;
			CPU->flag_Z = res;
			*(UINT32 *)(&DY) = res;
			CPU->flag_V = 0;
			{
				UINT32 msk = (((INT32)0x80000000) >> (sft + 0));
				src &= msk;
				if ((src) && (src != msk)) CPU->flag_V = C68K_SR_V;
			}
			RET(8)
		}

		if (sft == 0) CPU->flag_C = src << C68K_SR_C_SFT;
		else CPU->flag_C = 0;
		CPU->flag_X = CPU->flag_C;
		CPU->flag_V = (src) ? C68K_SR_V : 0;
		*(UINT32 *)(&DY) = 0;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(asl_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_X = CPU->flag_C = src >> (24 - sft);
	res = src << sft;
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	CPU->flag_V = 0;
	{
		UINT32 msk = (((INT32)0x80000000) >> (sft + 0));
		src &= msk;
		if ((src) && (src != msk)) CPU->flag_V = C68K_SR_V;
	}
	RET(8) }
OP(asl_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 8)
		{
			CPU->flag_X = CPU->flag_C = (src << sft) >> 0;
			res = (src << sft) & 0xff;
			CPU->flag_N = res >> 0;
			CPU->flag_Z = res;
			WRITE_REG_8(DY, res);
			CPU->flag_V = 0;
			{
				UINT32 msk = (((INT32)0x80000000) >> (sft + 24)) & 0xff;
				src &= msk;
				if ((src) && (src != msk)) CPU->flag_V = C68K_SR_V;
			}
			RET(6)
		}

		if (sft == 256) CPU->flag_C = src << C68K_SR_C_SFT;
		else CPU->flag_C = 0;
		CPU->flag_X = CPU->flag_C;
		CPU->flag_V = (src) ? C68K_SR_V : 0;
		WRITE_REG_8(DY, 0);
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(asl_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	if (sft < 8)
	{
		CPU->flag_X = CPU->flag_C = src << (0 + sft);
		res = src << sft;
		CPU->flag_N = res >> 0;
		CPU->flag_Z = res & 0xff;
		WRITE_REG_8(DY, res);
		CPU->flag_V = 0;
		if ((sft > 7) && (src)) CPU->flag_V = C68K_SR_V;
		else
		{
			UINT32 msk = (((INT32)0x80000000) >> (sft + 24)) & 0xff;
			src &= msk;
			if ((src) && (src != msk)) CPU->flag_V = C68K_SR_V;
		}
		RET(6)
	}

	if (src) CPU->flag_V = C68K_SR_V;
	else CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << C68K_SR_C_SFT;
	res = 0;
	WRITE_REG_8(DY, res);
	CPU->flag_N = 0;
	CPU->flag_Z = 0;
	RET(6) }
OP(asr_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << C68K_SR_C_SFT;
	res = (src >> 1) | (src & (1 << 15));
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(asr_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = (INT32)(INT16)DY;
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 16)
		{
			CPU->flag_V = 0;
			CPU->flag_X = CPU->flag_C = (src >> (sft - 1)) << C68K_SR_C_SFT;
			res = ((INT32)src) >> sft;
			CPU->flag_N = res >> 8;
			CPU->flag_Z = res;
			WRITE_REG_16(DY, res);
			RET(6)
		}

		if (src & (1 << 15))
		{
			CPU->flag_N = C68K_SR_N;
			CPU->flag_Z = 1;
			CPU->flag_V = 0;
			CPU->flag_C = C68K_SR_C;
			CPU->flag_X = C68K_SR_X;
			res = 0xffff;
			WRITE_REG_16(DY, res);
			RET(6)
		}

		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		CPU->flag_C = 0;
		CPU->flag_X = 0;
		res = 0;
		WRITE_REG_16(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(asr_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = (INT32)(INT16)DY;
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = ((INT32)src) >> sft;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(asr_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = (INT32)DY;
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 32)
		{
			CPU->flag_V = 0;
			CPU->flag_X = CPU->flag_C = (src >> (sft - 1)) << C68K_SR_C_SFT;
			res = ((INT32)src) >> sft;
			CPU->flag_N = res >> 24;
			CPU->flag_Z = res;
			*(UINT32 *)(&DY) = res;
			RET(8)
		}

		if (src & (1 << 31))
		{
			CPU->flag_N = C68K_SR_N;
			CPU->flag_Z = 1;
			CPU->flag_V = 0;
			CPU->flag_C = C68K_SR_C;
			CPU->flag_X = C68K_SR_X;
			res = 0xffffffff;
			*(UINT32 *)(&DY) = res;
			RET(8)
		}

		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		CPU->flag_C = 0;
		CPU->flag_X = 0;
		res = 0;
		*(UINT32 *)(&DY) = res;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(asr_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = (INT32)DY;
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = ((INT32)src) >> sft;
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(asr_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = (INT32)(INT8)DY;
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 8)
		{
			CPU->flag_V = 0;
			CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
			res = ((INT32)src) >> sft;
			CPU->flag_N = res >> 0;
			CPU->flag_Z = res;
			WRITE_REG_8(DY, res);
			RET(6)
		}

		if (src & (1 << 7))
		{
			CPU->flag_N = C68K_SR_N;
			CPU->flag_Z = 1;
			CPU->flag_V = 0;
			CPU->flag_C = C68K_SR_C;
			CPU->flag_X = C68K_SR_X;
			res = 0xff;
			WRITE_REG_8(DY, res);
			RET(6)
		}

		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		CPU->flag_C = 0;
		CPU->flag_X = 0;
		res = 0;
		WRITE_REG_8(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(asr_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = (INT32)(INT8)DY;
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = ((INT32)src) >> sft;
	CPU->flag_N = res >> 0;
	CPU->flag_Z = res;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(bcc_16) { Bcc_16(CC) }
OP(bcc_8) { Bcc_8(CC) }
OP(bchg_32_r_d) { BITOP_DYNAMIC(CHG, 32, D) }
OP(bchg_32_s_d) { BITOP_STATIC(CHG, 32, D) }
OP(bchg_8_r_m) { BITOP_DYNAMIC(CHG, 8, M) }
OP(bchg_8_s_m) { BITOP_STATIC(CHG, 8, M) }
OP(bclr_32_r_d) { BITOP_DYNAMIC(CLR, 32, D) }
OP(bclr_32_s_d) { BITOP_STATIC(CLR, 32, D) }
OP(bclr_8_r_m) { BITOP_DYNAMIC(CLR, 8, M) }
OP(bclr_8_s_m) { BITOP_STATIC(CLR, 8, M) }
OP(bcs_16) { Bcc_16(CS) }
OP(bcs_8) { Bcc_8(CS) }
OP(beq_16) { Bcc_16(EQ) }
OP(beq_8) { Bcc_8(EQ) }
OP(bge_16) { Bcc_16(GE) }
OP(bge_8) { Bcc_8(GE) }
OP(bgt_16) { Bcc_16(GT) }
OP(bgt_8) { Bcc_8(GT) }
OP(bhi_16) { Bcc_16(HI) }
OP(bhi_8) { Bcc_8(HI) }
OP(ble_16) { Bcc_16(LE) }
OP(ble_8) { Bcc_8(LE) }
OP(bls_16) { Bcc_16(LS) }
OP(bls_8) { Bcc_8(LS) }
OP(blt_16) { Bcc_16(LT) }
OP(blt_8) { Bcc_8(LT) }
OP(bmi_16) { Bcc_16(MI) }
OP(bmi_8) { Bcc_8(MI) }
OP(bne_16) { Bcc_16(NE) }
OP(bne_8) { Bcc_8(NE) }
OP(bpl_16) { Bcc_16(PL) }
OP(bpl_8) { Bcc_8(PL) }
OP(bra_16) { PC += READSX_IMM_16();
	ADJUST_PC()
	SET_PC(PC)
	RET(10) }
OP(bra_8) { PC += (INT32)(INT8)Opcode;
	RET(10) }
OP(bset_32_r_d) { BITOP_DYNAMIC(SET, 32, D) }
OP(bset_32_s_d) { BITOP_STATIC(SET, 32, D) }
OP(bset_8_r_m) { BITOP_DYNAMIC(SET, 8, M) }
OP(bset_8_s_m) { BITOP_STATIC(SET, 8, M) }
OP(bsr_16) { res = READSX_IMM_16();
	ADJUST_PC()
	PUSH_32_F(PC + 2)
	PC += res;
	SET_PC(PC)
	RET(18) }
OP(bsr_8) { res = GET_PC();
	PUSH_32_F(res)
	PC += MAKE_INT_8(Opcode);
	RET(18) }
OP(btst_32_r_d) { BITOP_DYNAMIC(TST, 32, D) }
OP(btst_32_s_d) { BITOP_STATIC(TST, 32, D) }
OP(btst_8_r_m) { BITOP_DYNAMIC(TST, 8, M) }
OP(btst_8_s_m) { BITOP_STATIC(TST, 8, M) }
OP(bvc_16) { Bcc_16(VC) }
OP(bvc_8) { Bcc_8(VC) }
OP(bvs_16) { Bcc_16(VS) }
OP(bvs_8) { Bcc_8(VS) }
OP(chk_16_d) { CHK(D) }
OP(chk_16_m) { CHK(M) }
OP(clr_16_d) { CLR(16, D, D) }
OP(clr_16_m) { CLR(16, M, M) }
OP(clr_32_d) { CLR(32, D, D) }
OP(clr_32_m) { CLR(32, M, M) }
OP(clr_8_d) { CLR(8, D, D) }
OP(clr_8_m) { CLR(8, M, M) }
OP(cmp_16_a) { CMP(16, A) }
OP(cmp_16_d) { CMP(16, D) }
OP(cmp_16_m) { CMP(16, M) }
OP(cmp_32_a) { CMP(32, A) }
OP(cmp_32_d) { CMP(32, D) }
OP(cmp_32_m) { CMP(32, M) }
OP(cmp_8_d) { CMP(8, D) }
OP(cmp_8_m) { CMP(8, M) }
OP(cmpa_16_a) { CMPA(16, A) }
OP(cmpa_16_d) { CMPA(16, D) }
OP(cmpa_16_m) { CMPA(16, M) }
OP(cmpa_32_a) { CMPA(32, A) }
OP(cmpa_32_d) { CMPA(32, D) }
OP(cmpa_32_m) { CMPA(32, M) }
OP(cmpi_16_d) { CMPI(16, D, D) }
OP(cmpi_16_m) { CMPI(16, M, M) }
OP(cmpi_32_d) { CMPI(32, D, D) }
OP(cmpi_32_m) { CMPI(32, M, M) }
OP(cmpi_8_d) { CMPI(8, D, D) }
OP(cmpi_8_m) { CMPI(8, M, M) }
OP(cmpm_16) { CMPM(16, PI, PI) }
OP(cmpm_32) { CMPM(32, PI, PI) }
OP(cmpm_8) { CMPM(8,  PI, PI) }
OP(cmpm_8_ax7) { CMPM(8,  PI7, PI) }
OP(cmpm_8_axy7) { CMPM(8,  PI7, PI7) }
OP(cmpm_8_ay7) { CMPM(8,  PI, PI7) }
OP(dbcc_16) { if (!c68k_test_cc(CPU, (Opcode >> 8) & 0xfu)) DBF() DBT() }
OP(dbf_16) { DBF() }
OP(divs_16_d) { DIVS(D) }
OP(divs_16_m) { DIVS(M) }
OP(divu_16_d) { DIVU(D) }
OP(divu_16_m) { DIVU(M) }
OP(eor_16_d) { EOR(16, D, D) }
OP(eor_16_m) { EOR(16, M, M) }
OP(eor_32_d) { EOR(32, D, D) }
OP(eor_32_m) { EOR(32, M, M) }
OP(eor_8_d) { EOR(8, D, D) }
OP(eor_8_m) { EOR(8, M, M) }
OP(eori_16_d) { EORI(16, D, D) }
OP(eori_16_m) { EORI(16, M, M) }
OP(eori_16_toc) { LOGOP_TOC(^=) }
OP(eori_16_tos) { LOGOP_TOS(^=) }
OP(eori_32_d) { EORI(32, D, D) }
OP(eori_32_m) { EORI(32, M, M) }
OP(eori_8_d) { EORI(8, D, D) }
OP(eori_8_m) { EORI(8, M, M) }
OP(exg_32_aa) { EXG(A, A) }
OP(exg_32_da) { EXG(D, A) }
OP(exg_32_dd) { EXG(D, D) }
OP(ext_16) { EXT(8, 16) }
OP(ext_32) { EXT(16, 32) }
OP(jmp_32_m) { JMP(M) }
OP(jsr_32_m) { JSR(M) }
OP(lea_32_m) { LEA(M) }
OP(link_16) { EA_AI(32, Y)
	PUSH_32_F(adr)
	AY = A7;
	A7 += READSX_I(16, NA);
	RET(16) }
OP(link_16_a7) { A7 -= 4;
	WRITE_MEM_32PD(A7, A7);
	A7 += READSX_I(16, NA);
	RET(16) }
OP(lsl_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src >> 7;
	res = src << 1;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(lsl_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft <= 16)
		{
			CPU->flag_X = CPU->flag_C = (src << sft) >> 8;
			res = (src << sft) & 0xffff;
			CPU->flag_V = 0;
			CPU->flag_N = res >> 8;
			CPU->flag_Z = res;
			WRITE_REG_16(DY, res);
			RET(6)
		}

		CPU->flag_X = CPU->flag_C = 0;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		WRITE_REG_16(DY, 0);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(lsl_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src >> (8 - sft);
	res = src << sft;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(lsl_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 32)
		{
			CPU->flag_X = CPU->flag_C = (src >> (32 - sft)) << C68K_SR_C_SFT;
			res = src << sft;
			CPU->flag_V = 0;
			CPU->flag_N = res >> 24;
			CPU->flag_Z = res;
			*(UINT32 *)(&DY) = res;
			RET(8)
		}

		if (sft == 32) CPU->flag_C = src << C68K_SR_C_SFT;
		else CPU->flag_C = 0;
		CPU->flag_X = CPU->flag_C;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		*(UINT32 *)(&DY) = 0;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(lsl_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src >> (24 - sft);
	res = src << sft;
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(lsl_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft <= 8)
		{
			CPU->flag_X = CPU->flag_C = (src << sft) >> 0;
			res = (src << sft) & 0xff;
			CPU->flag_V = 0;
			CPU->flag_N = res >> 0;
			CPU->flag_Z = res;
			WRITE_REG_8(DY, res);
			RET(6)
		}

		CPU->flag_X = CPU->flag_C = 0;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		WRITE_REG_8(DY, 0);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(lsl_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << (0 + sft);
	res = src << sft;
	CPU->flag_N = res >> 0;
	CPU->flag_Z = res & 0xff;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(lsr_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_N = CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << C68K_SR_C_SFT;
	res = src >> 1;
	CPU->flag_Z = res;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(lsr_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft <= 16)
		{
			CPU->flag_N = CPU->flag_V = 0;
			CPU->flag_X = CPU->flag_C = (src >> (sft - 1)) << C68K_SR_C_SFT;
			res = src >> sft;
			CPU->flag_Z = res;
			WRITE_REG_16(DY, res);
			RET(6)
		}

		CPU->flag_X = CPU->flag_C = 0;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		res = 0;
		WRITE_REG_16(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(lsr_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	CPU->flag_N = CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = src >> sft;
	CPU->flag_Z = res;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(lsr_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft < 32)
		{
			CPU->flag_N = CPU->flag_V = 0;
			CPU->flag_X = CPU->flag_C = (src >> (sft - 1)) << C68K_SR_C_SFT;
			res = src >> sft;
			CPU->flag_Z = res;
			*(UINT32 *)(&DY) = res;
			RET(8)
		}

		if (sft == 32) CPU->flag_C = src >> (31 - C68K_SR_C_SFT);
		else CPU->flag_C = 0;
		CPU->flag_X = CPU->flag_C;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		res = 0;
		*(UINT32 *)(&DY) = res;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(lsr_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_N = CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = src >> sft;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(lsr_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft <= 8)
		{
			CPU->flag_N = CPU->flag_V = 0;
			CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
			res = src >> sft;
			CPU->flag_Z = res;
			WRITE_REG_8(DY, res);
			RET(6)
		}

		CPU->flag_X = CPU->flag_C = 0;
		CPU->flag_N = 0;
		CPU->flag_Z = 0;
		CPU->flag_V = 0;
		res = 0;
		WRITE_REG_8(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(lsr_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	CPU->flag_N = CPU->flag_V = 0;
	CPU->flag_X = CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = src >> sft;
	CPU->flag_Z = res;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(move_16_d_a) { MOVE(16, D, A) }
OP(move_16_d_d) { MOVE(16, D, D) }
OP(move_16_d_m) { MOVE(16, D, M) }
OP(move_16_frs_d) { MOVE_FRS(D, D) }
OP(move_16_frs_m) { MOVE_FRS(M, M) }
OP(move_16_md_a) { MOVE(16, MD, A) }
OP(move_16_md_d) { MOVE(16, MD, D) }
OP(move_16_md_m) { MOVE(16, MD, M) }
OP(move_16_toc_d) { MOVE_TOC(D) }
OP(move_16_toc_m) { MOVE_TOC(M) }
OP(move_16_tos_d) { MOVE_TOS(D) }
OP(move_16_tos_m) { MOVE_TOS(M) }
OP(move_32_d_a) { MOVE(32, D, A) }
OP(move_32_d_d) { MOVE(32, D, D) }
OP(move_32_d_m) { MOVE(32, D, M) }
OP(move_32_fru) { MOVEUSP(AY, CPU->USP) }
OP(move_32_md_a) { MOVE(32, MD, A) }
OP(move_32_md_d) { MOVE(32, MD, D) }
OP(move_32_md_m) { MOVE(32, MD, M) }
OP(move_32_tou) { MOVEUSP(CPU->USP, AY) }
OP(move_8_d_d) { MOVE(8, D, D) }
OP(move_8_d_m) { MOVE(8, D, M) }
OP(move_8_md_d) { MOVE(8, MD, D) }
OP(move_8_md_m) { MOVE(8, MD, M) }
OP(movea_16_a) { MOVEA(16, A) }
OP(movea_16_d) { MOVEA(16, D) }
OP(movea_16_m) { MOVEA(16, M) }
OP(movea_32_a) { MOVEA(32, A) }
OP(movea_32_d) { MOVEA(32, D) }
OP(movea_32_m) { MOVEA(32, M) }
OP(movem_16_er_m) { MOVEM_ER(16, M) }
OP(movem_16_er_pi) { MOVEM_ER_PI(16, Y) }
OP(movem_16_re_m) { MOVEM_RE(16, M) }
OP(movem_16_re_pd) { MOVEM_RE_PD(16, Y) }
OP(movem_32_er_m) { MOVEM_ER(32, M) }
OP(movem_32_er_pi) { MOVEM_ER_PI(32, Y) }
OP(movem_32_re_m) { MOVEM_RE(32, M) }
OP(movem_32_re_pd) { MOVEM_RE_PD(32, Y) }
OP(movep_16_er) { EA_DI(NA, Y)
	res  = READ_MEM_8(adr + 0);
	res <<= 8;
	res |= READ_MEM_8(adr + 2);
	EA_WRITE_RESULT(16, D, X)
	RET(16) }
OP(movep_16_re) { EA_READ_D(16, X, res)
	EA_DI(NA, Y)
	WRITE_MEM_8(adr + 2, res);
	res >>= 8;
	WRITE_MEM_8(adr + 0, res);
	RET(16) }
OP(movep_32_er) { EA_DI(NA, Y)
	res  = READ_MEM_8(adr + 0);
	res <<= 8;
	res |= READ_MEM_8(adr + 2);
	res <<= 8;
	res |= READ_MEM_8(adr + 4);
	res <<= 8;
	res |= READ_MEM_8(adr + 6);
	EA_WRITE_RESULT(32, D, X)
	RET(24) }
OP(movep_32_re) { EA_READ_D(32, X, res)
	EA_DI(NA, Y)
	WRITE_MEM_8(adr + 6, res);
	res >>= 8;
	WRITE_MEM_8(adr + 4, res);
	res >>= 8;
	WRITE_MEM_8(adr + 2, res);
	res >>= 8;
	WRITE_MEM_8(adr + 0, res);
	RET(24) }
OP(moveq_32) { res = MAKE_INT_8(Opcode);
	FLAG_C = CFLAG_CLEAR;
	FLAG_V = VFLAG_CLEAR;
	FLAG_N = res;
	FLAG_Z = res;
	EA_WRITE_RESULT(32, D, X)
	RET(4) }
OP(muls_16_d) { MULS(D) }
OP(muls_16_m) { MULS(M) }
OP(mulu_16_d) { MULU(D) }
OP(mulu_16_m) { MULU(M) }
OP(nbcd_8_d) { NBCD(D, D) }
OP(nbcd_8_m) { NBCD(M, M) }
OP(neg_16_d) { NEG(16, D, D) }
OP(neg_16_m) { NEG(16, M, M) }
OP(neg_32_d) { NEG(32, D, D) }
OP(neg_32_m) { NEG(32, M, M) }
OP(neg_8_d) { NEG(8, D, D) }
OP(neg_8_m) { NEG(8, M, M) }
OP(negx_16_d) { NEGX(16, D, D) }
OP(negx_16_m) { NEGX(16, M, M) }
OP(negx_32_d) { NEGX(32, D, D) }
OP(negx_32_m) { NEGX(32, M, M) }
OP(negx_8_d) { NEGX(8, D, D) }
OP(negx_8_m) { NEGX(8, M, M) }
OP(nop) { RET(4) }
OP(not_16_d) { NOT(16, D, D) }
OP(not_16_m) { NOT(16, M, M) }
OP(not_32_d) { NOT(32, D, D) }
OP(not_32_m) { NOT(32, M, M) }
OP(not_8_d) { NOT(8, D, D) }
OP(not_8_m) { NOT(8, M, M) }
OP(or_16_er_d) { OR_ER(16, D) }
OP(or_16_er_m) { OR_ER(16, M) }
OP(or_16_re_m) { OR_RE(16, M) }
OP(or_32_er_d) { OR_ER_RI32(D) }
OP(or_32_er_m) { OR_ER_RI32(M) }
OP(or_32_re_m) { OR_RE(32, M) }
OP(or_8_er_d) { OR_ER(8, D) }
OP(or_8_er_m) { OR_ER(8, M) }
OP(or_8_re_m) { OR_RE(8, M) }
OP(ori_16_d) { ORI(16, D, D) }
OP(ori_16_m) { ORI(16, M, M) }
OP(ori_16_toc) { LOGOP_TOC(|=) }
OP(ori_16_tos) { LOGOP_TOS(|=) }
OP(ori_32_d) { ORI(32, D, D) }
OP(ori_32_m) { ORI(32, M, M) }
OP(ori_8_d) { ORI(8, D, D) }
OP(ori_8_m) { ORI(8, M, M) }
OP(pea_32_m) { PEA(M) }
OP(reset) { if (FLAG_S)
	{
		CPU->Reset_CallBack();
		RET(132)
	}
	SWAP_SP_NOCHECK()
	EXCEPTION(C68K_PRIVILEGE_VIOLATION_EX)
	RET(40) }
OP(rol_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_V = 0;
	CPU->flag_C = src >> 7;
	res = (src << 1) | (src >> 15);
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(rol_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft &= 0x0f)
		{
			CPU->flag_C = (src << sft) >> 8;
			res = ((src << sft) | (src >> (16 - sft))) & 0xffff;
			CPU->flag_V = 0;
			CPU->flag_N = res >> 8;
			CPU->flag_Z = res;
			WRITE_REG_16(DY, res);
			RET(6)
		}

		CPU->flag_V = 0;
		CPU->flag_C = src << C68K_SR_C_SFT;
		CPU->flag_N = src >> 8;
		CPU->flag_Z = src;
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(rol_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	CPU->flag_V = 0;
	CPU->flag_C = src >> (8 - sft);
	res = (src << sft) | (src >> (16 - sft));
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(rol_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft &= 0x1f)
		{
			CPU->flag_C = (src >> (32 - sft)) << C68K_SR_C_SFT;
			res = (src << sft) | (src >> (32 - sft));
			CPU->flag_V = 0;
			CPU->flag_N = res >> 24;
			CPU->flag_Z = res;
			*(UINT32 *)(&DY) = res;
			RET(8)
		}

		CPU->flag_V = 0;
		CPU->flag_C = src << C68K_SR_C_SFT;
		CPU->flag_N = src >> 24;
		CPU->flag_Z = src;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(rol_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_V = 0;
	CPU->flag_C = src >> (24 - sft);
	res = (src << sft) | (src >> (32 - sft));
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(rol_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		if (sft &= 0x07)
		{
			CPU->flag_C = (src << sft) >> 0;
			res = ((src << sft) | (src >> (8 - sft))) & 0xff;
			CPU->flag_V = 0;
			CPU->flag_N = res >> 0;
			CPU->flag_Z = res;
			WRITE_REG_8(DY, res);
			RET(6)
		}

		CPU->flag_V = 0;
		CPU->flag_C = src << C68K_SR_C_SFT;
		CPU->flag_N = src >> 0;
		CPU->flag_Z = src;
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(rol_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	CPU->flag_V = 0;
	CPU->flag_C = src << (0 + sft);
	res = (src << sft) | (src >> (8 - sft));
	CPU->flag_N = res >> 0;
	CPU->flag_Z = res & 0xff;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(ror_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_V = 0;
	CPU->flag_C = src << C68K_SR_C_SFT;
	res = (src >> 1) | (src << 15);
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(ror_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft &= 0x0f;

		CPU->flag_C = (src >> ((sft - 1) & 15)) << C68K_SR_C_SFT;
		res = (src >> sft) | (src << (16 - sft));
		CPU->flag_V = 0;
		CPU->flag_N = res >> 8;
		CPU->flag_Z = res & 0xffff;
		WRITE_REG_16(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(ror_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	CPU->flag_V = 0;
	CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = (src >> sft) | (src << (16 - sft));
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(ror_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft &= 0x1f;

		CPU->flag_C = (src >> ((sft - 1) & 31)) << C68K_SR_C_SFT;
		res = (src >> sft) | (src << (32 - sft));
		CPU->flag_V = 0;
		CPU->flag_N = res >> 24;
		CPU->flag_Z = res;
		*(UINT32 *)(&DY) = res;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(ror_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_V = 0;
	CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = (src >> sft) | (src << (32 - sft));
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(ror_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft &= 0x07;

		CPU->flag_C = src << (C68K_SR_C_SFT - ((sft - 1) & 7));
		res = (src >> sft) | (src << (8 - sft));
		CPU->flag_V = 0;
		CPU->flag_N = res >> 0;
		CPU->flag_Z = res & 0xff;
		WRITE_REG_8(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = 0;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(ror_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	CPU->flag_V = 0;
	CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	res = (src >> sft) | (src << (8 - sft));
	CPU->flag_N = res >> 0;
	CPU->flag_Z = res & 0xff;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(roxl_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_V = 0;
	res = (src << 1) | ((CPU->flag_X & C68K_SR_X) >> 8);
	CPU->flag_X = CPU->flag_C = src >> 7;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(roxl_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft %= 17;

		src |= (CPU->flag_X & C68K_SR_X) << 8;
		res = (src << sft) | (src >> (17 - sft));
		CPU->flag_X = CPU->flag_C = res >> 8;
		CPU->flag_V = 0;
		CPU->flag_N = res >> 8;
		CPU->flag_Z = res & 0xffff;
		WRITE_REG_16(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = CPU->flag_X;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(roxl_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	src |= (CPU->flag_X & C68K_SR_X) << 8;
	res = (src << sft) | (src >> (17 - sft));
	CPU->flag_X = CPU->flag_C = res >> 8;
	CPU->flag_V = 0;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(roxl_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft %= 33;

		if (sft != 0)
		{
			if (sft == 1) res = (src << 1) | ((CPU->flag_X >> ((C68K_SR_X_SFT + 1) - 1)) & 1);
			else res = (src << sft) | (src >> (33 - sft)) | (((CPU->flag_X >> ((C68K_SR_X_SFT + 1) - 1)) & 1) << (sft - 1));
			CPU->flag_X = (src >> (32 - sft)) << C68K_SR_X_SFT;
		}
		else res = src;
		CPU->flag_C = CPU->flag_X;
		CPU->flag_V = 0;
		CPU->flag_N = res >> 24;
		CPU->flag_Z = res;
		*(UINT32 *)(&DY) = res;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = CPU->flag_X;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(roxl_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_C = src >> ((32 - C68K_SR_C_SFT) - sft);
	if (sft == 1) res = (src << 1) | ((CPU->flag_X & C68K_SR_X) >> ((C68K_SR_X_SFT + 1) - 1));
	else res = (src << sft) | (src >> (33 - sft)) | ((CPU->flag_X & C68K_SR_X) >> ((C68K_SR_X_SFT + 1) - sft));
	CPU->flag_X = CPU->flag_C;
	CPU->flag_V = 0;
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(roxl_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft %= 9;

		src |= (CPU->flag_X & C68K_SR_X) << 0;
		res = (src << sft) | (src >> (9 - sft));
		CPU->flag_X = CPU->flag_C = res >> 0;
		CPU->flag_V = 0;
		CPU->flag_N = res >> 0;
		CPU->flag_Z = res & 0xff;
		WRITE_REG_8(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = CPU->flag_X;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(roxl_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	src |= (CPU->flag_X & C68K_SR_X) << 0;
	res = (src << sft) | (src >> (9 - sft));
	CPU->flag_X = CPU->flag_C = res >> 0;
	CPU->flag_V = 0;
	CPU->flag_N = res >> 0;
	CPU->flag_Z = res & 0xff;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(roxr_16_m) { EA_M(16, Y)
	src = READ_MEM_16(adr);
	CPU->flag_V = 0;
	res = (src >> 1) | ((CPU->flag_X & C68K_SR_X) << 7);
	CPU->flag_C = CPU->flag_X = src << C68K_SR_C_SFT;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res;
	WRITE_MEM_16(adr, res);
	RET(8) }
OP(roxr_16_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_16(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft %= 17;

		src |= (CPU->flag_X & C68K_SR_X) << 8;
		res = (src >> sft) | (src << (17 - sft));
		CPU->flag_X = CPU->flag_C = res >> 8;
		CPU->flag_V = 0;
		CPU->flag_N = res >> 8;
		CPU->flag_Z = res & 0xffff;
		WRITE_REG_16(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = CPU->flag_X;
	CPU->flag_N = src >> 8;
	CPU->flag_Z = src;
	RET(6) }
OP(roxr_16_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_16(DY);
	src |= (CPU->flag_X & C68K_SR_X) << 8;
	res = (src >> sft) | (src << (17 - sft));
	CPU->flag_X = CPU->flag_C = res >> 8;
	CPU->flag_V = 0;
	CPU->flag_N = res >> 8;
	CPU->flag_Z = res & 0xffff;
	WRITE_REG_16(DY, res);
	RET(6) }
OP(roxr_32_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_32(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft %= 33;

		if (sft != 0)
		{
			if (sft == 1) res = (src >> 1) | ((CPU->flag_X & C68K_SR_X) << (32 - (C68K_SR_X_SFT + 1)));
			else res = (src >> sft) | (src << (33 - sft)) | (((CPU->flag_X & C68K_SR_X) << (32 - (C68K_SR_X_SFT + 1))) >> (sft - 1));
			CPU->flag_X = (src >> (32 - sft)) << C68K_SR_X_SFT;
		}
		else res = src;
		CPU->flag_C = CPU->flag_X;
		CPU->flag_V = 0;
		CPU->flag_N = res >> 24;
		CPU->flag_Z = res;
		*(UINT32 *)(&DY) = res;
		RET(8)
	}

	CPU->flag_V = 0;
	CPU->flag_C = CPU->flag_X;
	CPU->flag_N = src >> 24;
	CPU->flag_Z = src;
	RET(8) }
OP(roxr_32_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_32(DY);
	CPU->flag_C = src << ((C68K_SR_C_SFT + 1) - sft);
	if (sft == 1) res = (src >> 1) | ((CPU->flag_X & C68K_SR_X) << (32 - (C68K_SR_X_SFT + 1)));
	else res = (src >> sft) | (src << (33 - sft)) | ((CPU->flag_X & C68K_SR_X) << (32 - (C68K_SR_X_SFT + sft)));
	CPU->flag_X = CPU->flag_C;
	CPU->flag_V = 0;
	CPU->flag_N = res >> 24;
	CPU->flag_Z = res;
	*(UINT32 *)(&DY) = res;
	RET(8) }
OP(roxr_8_r) { UINT32 sft;

	sft = DX & 0x3f;
	src = READ_REG_8(DY);
	if (sft)
	{
		USE_CYCLES(sft << 1)
		sft %= 9;

		src |= (CPU->flag_X & C68K_SR_X) << 0;
		res = (src >> sft) | (src << (9 - sft));
		CPU->flag_X = CPU->flag_C = res >> 0;
		CPU->flag_V = 0;
		CPU->flag_N = res >> 0;
		CPU->flag_Z = res & 0xff;
		WRITE_REG_8(DY, res);
		RET(6)
	}

	CPU->flag_V = 0;
	CPU->flag_C = CPU->flag_X;
	CPU->flag_N = src >> 0;
	CPU->flag_Z = src;
	RET(6) }
OP(roxr_8_s) { UINT32 sft;

	sft = (((Opcode >> 9) - 1) & 7) + 1;
	USE_CYCLES(sft << 1)
	src = READ_REG_8(DY);
	src |= (CPU->flag_X & C68K_SR_X) << 0;
	res = (src >> sft) | (src << (9 - sft));
	CPU->flag_X = CPU->flag_C = res >> 0;
	CPU->flag_V = 0;
	CPU->flag_N = res >> 0;
	CPU->flag_Z = res & 0xff;
	WRITE_REG_8(DY, res);
	RET(6) }
OP(rte_32) { if (FLAG_S)
	{
		POP_16_F(res)
		SET_SR(res)
		POP_32_F(res)
		SET_PC(res)
		SWAP_SP()
		RET_INT(20)
	}
	SWAP_SP_NOCHECK()
	EXCEPTION(C68K_PRIVILEGE_VIOLATION_EX)
	RET(34) }
OP(rtr_32) { POP_16_F(res)
	SET_CCR(res)
	POP_32_F(res)
	SET_PC(res)
	RET(20) }
OP(rts_32) { POP_32_F(res)
	SET_PC(res)
	RET(16) }
OP(sbcd_8_mm) { SBCD(M, PD,  PD) }
OP(sbcd_8_mm_ax7) { SBCD(M, PD7, PD) }
OP(sbcd_8_mm_axy7) { SBCD(M, PD7, PD7) }
OP(sbcd_8_mm_ay7) { SBCD(M, PD,  PD7) }
OP(sbcd_8_rr) { SBCD(D, D,   D) }
OP(scc_8_d) { if (c68k_test_cc(CPU, (Opcode >> 8) & 0xfu)) { WRITE_REG_8(DY, 0xff); RET(6) } WRITE_REG_8(DY, 0); RET(4) }
OP(scc_8_m) { EA_M(8, Y) if (c68k_test_cc(CPU, (Opcode >> 8) & 0xfu)) { WRITE_MEM_8(adr, 0xff); RET(8) } WRITE_MEM_8(adr, 0); RET(8) }
OP(stop) { if (FLAG_S)
	{
		EA_READ_I(16, NA, res)
		res &= C68K_SR_MASK;
		SET_SR(res)
		SWAP_SP()
		RET_HALT()
	}
	PC += 2;
	SWAP_SP_NOCHECK()
	EXCEPTION(C68K_PRIVILEGE_VIOLATION_EX)
	RET(40) }
OP(sub_16_er_a) { SUB_ER(16, A) }
OP(sub_16_er_d) { SUB_ER(16, D) }
OP(sub_16_er_m) { SUB_ER(16, M) }
OP(sub_16_re_m) { SUB_RE(16, M) }
OP(sub_32_er_a) { SUB_ER_RI32(A) }
OP(sub_32_er_d) { SUB_ER_RI32(D) }
OP(sub_32_er_m) { SUB_ER(32, M) }
OP(sub_32_re_m) { SUB_RE(32, M) }
OP(sub_8_er_d) { SUB_ER(8, D) }
OP(sub_8_er_m) { SUB_ER(8, M) }
OP(sub_8_re_m) { SUB_RE(8, M) }
OP(suba_16_a) { SUBA(16, A) }
OP(suba_16_d) { SUBA(16, D) }
OP(suba_16_m) { SUBA(16, M) }
OP(suba_32_a) { SUBA_RI32(A) }
OP(suba_32_d) { SUBA_RI32(D) }
OP(suba_32_m) { SUBA(32, M) }
OP(subi_16_d) { SUBI(16, D, D) }
OP(subi_16_m) { SUBI(16, M, M) }
OP(subi_32_d) { SUBI(32, D, D) }
OP(subi_32_m) { SUBI(32, M, M) }
OP(subi_8_d) { SUBI(8, D, D) }
OP(subi_8_m) { SUBI(8, M, M) }
OP(subq_16_a) { SUBQ_A(16) }
OP(subq_16_d) { SUBQ(16, D, D) }
OP(subq_16_m) { SUBQ(16, M, M) }
OP(subq_32_a) { SUBQ_A(32) }
OP(subq_32_d) { SUBQ(32, D, D) }
OP(subq_32_m) { SUBQ(32, M, M) }
OP(subq_8_d) { SUBQ(8, D, D) }
OP(subq_8_m) { SUBQ(8, M, M) }
OP(subx_16_mm) { SUBX(16, M, PD, PD) }
OP(subx_16_rr) { SUBX(16, D, D, D) }
OP(subx_32_mm) { SUBX(32, M, PD, PD) }
OP(subx_32_rr) { SUBX(32, D, D, D) }
OP(subx_8_mm) { SUBX(8,  M, PD, PD) }
OP(subx_8_mm_ax7) { SUBX(8,  M, PD7, PD) }
OP(subx_8_mm_axy7) { SUBX(8,  M, PD7, PD7) }
OP(subx_8_mm_ay7) { SUBX(8,  M, PD, PD7) }
OP(subx_8_rr) { SUBX(8,  D, D, D) }
OP(swap_32) { EA_READ_D(32, Y, res);
	res = (res >> 16) | (res << 16);
	FLAGS(32)
	EA_WRITE_RESULT(32, D, Y)
	RET(4) }
OP(tas_8_d) { TAS(D, D) }
#ifdef C68K_BUS_GENESIS
OP(tas_8_m) { EA_READ_M(8, Y, res) FLAGS(8) RET(TAS_CLOCKS_M + EA_CLOCKS_M_8) }
#else
OP(tas_8_m) { TAS(M, M) }
#endif
OP(trap) { SWAP_SP()
	res = C68K_TRAP_BASE_EX + (Opcode & 0x0f);
	EXCEPTION(res)
	RET(34) }
OP(trapv) { if (COND_VS())
	{
		SWAP_SP()
		EXCEPTION(C68K_TRAPV_EX);
		RET(34)
	}
	RET(4) }
OP(tst_16_d) { TST(16, D) }
OP(tst_16_m) { TST(16, M) }
OP(tst_32_d) { TST(32, D) }
OP(tst_32_m) { TST(32, M) }
OP(tst_8_d) { TST(8, D) }
OP(tst_8_m) { TST(8, M) }
OP(unlk_32) { EA_AI(32, Y)
	A7 = adr + 4;
	AY = READ_MEM_32(adr);
	RET(12) }
OP(unlk_32_a7) { A7 = READ_MEM_32(A7);
	RET(12) }
