// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#include "vtlb.h"
#include "EEMemoryTiming.h"
#include "R5900OpcodeTables.h"
#include "x86/iCore.h"
#include "x86/iR5900.h"

#include "common/Perf.h"

using namespace vtlb_private;
using namespace x86Emitter;

// we need enough for a 32-bit jump forwards (5 bytes)
static constexpr u32 LOADSTORE_PADDING = 5;

static void EmitRAMReadWait(int addr_reg)
{
	if (!EmuConfig.Cpu.EnableEERAMReadTiming || !(R5900::GetCurrentInstruction().flags & IS_LOAD))
		return;
	pxAssert(addr_reg == arg1reg.GetId());
	_freeX86reg(eax);
	_freeX86reg(edx);
	xMOV(eax, xRegister32(addr_reg));
	xSHR(eax, EEMemoryTiming::PAGE_BITS);
	xLEA(rdx, ptr[EEMemoryTiming::ReadWaitCycles.data()]);
	xMOVZX(eax, ptr8[rdx + rax]);
	xADD(ptr64[&cpuRegs.cycle], rax);
}

static void EmitRAMReadWait_Const(u32 addr_const)
{
	if (!EmuConfig.Cpu.EnableEERAMReadTiming || !(R5900::GetCurrentInstruction().flags & IS_LOAD))
		return;
	_freeX86reg(eax);
	// Read at runtime: remapping the data page need not invalidate its caller.
	xMOVZX(eax, ptr8[&EEMemoryTiming::ReadWaitCycles[addr_const >> EEMemoryTiming::PAGE_BITS]]);
	xADD(ptr64[&cpuRegs.cycle], rax);
}

//#define LOG_STORES

static u32 GetAllocatedGPRBitmask()
{
	u32 mask = 0;
	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		if (x86regs[i].inuse)
			mask |= (1u << i);
	}
	return mask;
}

static u32 GetAllocatedXMMBitmask()
{
	u32 mask = 0;
	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		if (xmmregs[i].inuse)
			mask |= (1u << i);
	}
	return mask;
}

// --------------------------------------------------------------------------------------
//  TLB exceptions in recompiled code
// --------------------------------------------------------------------------------------
// A loadstore which touches an unmapped (or invalid) page has to raise a TLB exception, with the guest
// state exactly as it was before the instruction. The trouble is that part of that state lives in host
// registers, and only the recompiler knows where. So the vtlb handler doesn't raise the exception, it
// records it (see vtlb_recFaultState), and the loadstore checks for it once the handler returns. If one
// is pending, it runs an "exception exit": code generated for that specific loadstore, which writes back
// every dirty guest register and unflushed constant, raises the exception, and leaves the block. The
// register cache is left untouched while generating it, since the normal path carries on as usual.
//
// - Loadstores compiled to the slow path (no fastmem, or a pc which faulted before) have their exit
//   emitted inline, next to the handler call.
// - Fastmem loadstores can't afford that, there are far too many of them and they nearly never fault.
//   Instead the register state is recorded with the backpatch info, and the exit is generated as part
//   of the backpatch thunk, if the loadstore faults on a page which raises a TLB exception.
// - Loadstores to a constant address which is unmapped at compile time are compiled as if the address
//   wasn't constant. The page will likely be mapped by the time the exception handler returns.
//
namespace
{
	// A guest register which lives in a host register, and has to be written back.
	struct CachedGuestReg
	{
		u8 host;
		u8 type;
		s8 reg;
	};

	// The guest state which hasn't been written back to cpuRegs/fpuRegs/VU0 at some point of a block.
	struct GuestState
	{
		u32 num_gprs = 0;
		u32 num_xmms = 0;
		u32 const_mask = 0;
		CachedGuestReg gprs[iREGCNT_GPR];
		CachedGuestReg xmms[iREGCNT_XMM];
		u64 consts[32];

		static constexpr u32 MAX_SERIALIZED_SIZE = 2 + sizeof(u32) + sizeof(gprs) + sizeof(xmms) + sizeof(consts);

		void Capture();
		u32 Serialize(u8* out) const;
		void Deserialize(const u8* in, u32 size);
		void EmitWriteback() const;
	};

	// Everything vtlb needs to store for a fastmem loadstore, taken from the current recompiler state.
	struct FastmemExceptionInfo
	{
		u8 data[GuestState::MAX_SERIALIZED_SIZE];
		vtlb_LoadStoreExceptionInfo info;

		FastmemExceptionInfo()
		{
			GuestState state;
			state.Capture();
			info.state = data;
			info.state_size = state.Serialize(data);
			info.block_cycles = scaleblockcycles();
			info.is_delay_slot = g_recompilingDelaySlot;
		}
	};
} // namespace

void GuestState::Capture()
{
	num_gprs = 0;
	num_xmms = 0;
	const_mask = 0;

	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		const _x86regs& r = x86regs[i];
		if (r.inuse && (r.mode & MODE_WRITE) && r.type != X86TYPE_TEMP)
			gprs[num_gprs++] = {static_cast<u8>(i), r.type, r.reg};
	}

	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		const _xmmregs& r = xmmregs[i];
		if (r.inuse && (r.mode & MODE_WRITE) && r.type != XMMTYPE_TEMP)
			xmms[num_xmms++] = {static_cast<u8>(i), r.type, r.reg};
	}

	for (u32 i = 1; i < 32; i++)
	{
		if (GPR_IS_DIRTY_CONST(i))
		{
			const_mask |= (1u << i);
			consts[i] = g_cpuConstRegs[i].UD[0];
		}
	}
}

u32 GuestState::Serialize(u8* out) const
{
	u8* ptr = out;
	*(ptr++) = static_cast<u8>(num_gprs);
	*(ptr++) = static_cast<u8>(num_xmms);
	std::memcpy(ptr, &const_mask, sizeof(const_mask));
	ptr += sizeof(const_mask);
	std::memcpy(ptr, gprs, sizeof(CachedGuestReg) * num_gprs);
	ptr += sizeof(CachedGuestReg) * num_gprs;
	std::memcpy(ptr, xmms, sizeof(CachedGuestReg) * num_xmms);
	ptr += sizeof(CachedGuestReg) * num_xmms;
	for (u32 i = 1; i < 32; i++)
	{
		if (const_mask & (1u << i))
		{
			std::memcpy(ptr, &consts[i], sizeof(u64));
			ptr += sizeof(u64);
		}
	}

	return static_cast<u32>(ptr - out);
}

void GuestState::Deserialize(const u8* in, u32 size)
{
	num_gprs = 0;
	num_xmms = 0;
	const_mask = 0;
	if (size == 0)
		return;

	const u8* ptr = in;
	num_gprs = *(ptr++);
	num_xmms = *(ptr++);
	std::memcpy(&const_mask, ptr, sizeof(const_mask));
	ptr += sizeof(const_mask);
	pxAssert(num_gprs <= iREGCNT_GPR && num_xmms <= iREGCNT_XMM);
	std::memcpy(gprs, ptr, sizeof(CachedGuestReg) * num_gprs);
	ptr += sizeof(CachedGuestReg) * num_gprs;
	std::memcpy(xmms, ptr, sizeof(CachedGuestReg) * num_xmms);
	ptr += sizeof(CachedGuestReg) * num_xmms;
	for (u32 i = 1; i < 32; i++)
	{
		if (const_mask & (1u << i))
		{
			std::memcpy(&consts[i], ptr, sizeof(u64));
			ptr += sizeof(u64);
		}
	}

	pxAssert(static_cast<u32>(ptr - in) == size);
}

void GuestState::EmitWriteback() const
{
	// The writeback functions work off the register cache, so make each entry look like it did when
	// the state was captured, then put it back. Nothing else about the register cache may change.
	for (u32 i = 0; i < num_gprs; i++)
	{
		const CachedGuestReg& r = gprs[i];
		const _x86regs saved = x86regs[r.host];
		x86regs[r.host].type = r.type;
		x86regs[r.host].reg = r.reg;
		_writebackX86Reg(r.host);
		x86regs[r.host] = saved;
	}

	for (u32 i = 0; i < num_xmms; i++)
	{
		const CachedGuestReg& r = xmms[i];
		const _xmmregs saved = xmmregs[r.host];
		xmmregs[r.host].type = r.type;
		xmmregs[r.host].reg = r.reg;
		_writebackXMMreg(r.host);
		xmmregs[r.host] = saved;
	}

	for (u32 i = 1; i < 32; i++)
	{
		if (const_mask & (1u << i))
			xWriteImm64ToMem(&cpuRegs.GPR.r[i].UD[0], rax, consts[i]);
	}
}

// Emits the exception exit for the loadstore which is being recompiled, at the current point of the block.
static void DynGen_TlbExceptionExit()
{
	GuestState state;
	state.Capture();
	state.EmitWriteback();
	recEmitTlbExceptionExit(pc, g_recompilingDelaySlot, scaleblockcycles());
}

/*
	// Pseudo-Code For the following Dynarec Implementations -->

	u32 vmv = vmap[addr>>VTLB_PAGE_BITS].raw();
	sptr ppf=addr+vmv;
	if (!(ppf<0))
	{
		data[0]=*reinterpret_cast<DataType*>(ppf);
		if (DataSize==128)
			data[1]=*reinterpret_cast<DataType*>(ppf+8);
		return 0;
	}
	else
	{
		//has to: translate, find function, call function
		u32 hand=(u8)vmv;
		u32 paddr=(ppf-hand) << 1;
		//Console.WriteLn("Translated 0x%08X to 0x%08X",params addr,paddr);
		return reinterpret_cast<TemplateHelper<DataSize,false>::HandlerType*>(RWFT[TemplateHelper<DataSize,false>::sidx][0][hand])(paddr,data);
	}

	// And in ASM it looks something like this -->

	mov eax,ecx;
	shr eax,VTLB_PAGE_BITS;
	mov rax,[rax*wordsize+vmap];
	add rcx,rax;
	js _fullread;

	//these are wrong order, just an example ...
	mov [rax],ecx;
	mov ecx,[rdx];
	mov [rax+4],ecx;
	mov ecx,[rdx+4];
	mov [rax+4+4],ecx;
	mov ecx,[rdx+4+4];
	mov [rax+4+4+4+4],ecx;
	mov ecx,[rdx+4+4+4+4];
	///....

	jmp cont;
	_fullread:
	movzx eax,al;
	sub   ecx,eax;
	call [eax+stuff];
	cont:
	........

*/

#ifdef LOG_STORES
static std::FILE* logfile;
static bool CheckLogFile()
{
	if (!logfile)
		logfile = std::fopen("C:\\Dumps\\comp\\memlog.bad.txt", "wb");
	return (logfile != nullptr);
}

static void LogWrite(u32 addr, u64 val)
{
	if (!CheckLogFile())
		return;

	std::fprintf(logfile, "%08X @ %u: %llx\n", addr, cpuRegs.cycle, val);
	std::fflush(logfile);
}

static void __vectorcall LogWriteQuad(u32 addr, __m128i val)
{
	if (!CheckLogFile())
		return;

	std::fprintf(logfile, "%08X @ %u: %llx %llx\n", addr, cpuRegs.cycle, val.m128i_u64[0], val.m128i_u64[1]);
	std::fflush(logfile);
}
#endif

namespace vtlb_private
{
	// ------------------------------------------------------------------------
	// Prepares eax and ecx for Direct or Indirect operations.
	//
	static void DynGen_PrepRegs(int addr_reg, int value_reg, u32 sz, bool xmm)
	{
		_freeX86reg(arg1regd);
		EE::Profiler.EmitMem(addr_reg);
		xMOV(arg1regd, xRegister32(addr_reg));

		if (value_reg >= 0)
		{
			if (sz == 128)
			{
				pxAssert(xmm);
				_freeXMMreg(xRegisterSSE::GetArgRegister(1, 0).GetId());
				xMOVAPS(xRegisterSSE::GetArgRegister(1, 0), xRegisterSSE::GetInstance(value_reg));
			}
			else if (xmm)
			{
				// 32bit xmms are passed in GPRs
				pxAssert(sz == 32);
				_freeX86reg(arg2regd);
				xMOVD(arg2regd, xRegisterSSE(value_reg));
			}
			else
			{
				_freeX86reg(arg2regd);
				xMOV(arg2reg, xRegister64(value_reg));
			}
		}

		xMOV(eax, arg1regd);
		xSHR(eax, VTLB_PAGE_BITS);
		xMOV(rax, ptrNative[xComplexAddress(arg3reg, vtlbdata.vmap, rax * wordsize)]);
		xADD(arg1reg, rax);
	}

	// ------------------------------------------------------------------------
	static void DynGen_DirectRead(u32 bits, bool sign)
	{
		pxAssert(bits == 8 || bits == 16 || bits == 32 || bits == 64 || bits == 128);

		switch (bits)
		{
			case 8:
				if (sign)
					xMOVSX(rax, ptr8[arg1reg]);
				else
					xMOVZX(rax, ptr8[arg1reg]);
				break;

			case 16:
				if (sign)
					xMOVSX(rax, ptr16[arg1reg]);
				else
					xMOVZX(rax, ptr16[arg1reg]);
				break;

			case 32:
				if (sign)
					xMOVSX(rax, ptr32[arg1reg]);
				else
					xMOV(eax, ptr32[arg1reg]);
				break;

			case 64:
				xMOV(rax, ptr64[arg1reg]);
				break;

			case 128:
				xMOVAPS(xmm0, ptr128[arg1reg]);
				break;

			jNO_DEFAULT
		}
	}

	// ------------------------------------------------------------------------
	static void DynGen_DirectWrite(u32 bits)
	{
		switch (bits)
		{
			case 8:
				xMOV(ptr[arg1reg], xRegister8(arg2regd));
				break;

			case 16:
				xMOV(ptr[arg1reg], xRegister16(arg2regd));
				break;

			case 32:
				xMOV(ptr[arg1reg], arg2regd);
				break;

			case 64:
				xMOV(ptr[arg1reg], arg2reg);
				break;

			case 128:
				xMOVAPS(ptr[arg1reg], xRegisterSSE::GetArgRegister(1, 0));
				break;
		}
	}
} // namespace vtlb_private

static constexpr u32 INDIRECT_DISPATCHER_SIZE = 32;
static constexpr u32 INDIRECT_DISPATCHERS_SIZE = 2 * 5 * 2 * INDIRECT_DISPATCHER_SIZE;
static u8* m_IndirectDispatchers = nullptr;

// ------------------------------------------------------------------------
// mode        - 0 for read, 1 for write!
// operandsize - 0 thru 4 represents 8, 16, 32, 64, and 128 bits.
//
static u8* GetIndirectDispatcherPtr(int mode, int operandsize, int sign = 0)
{
	pxAssert(mode || operandsize >= 3 ? !sign : true);

	return &m_IndirectDispatchers[(mode * (8 * INDIRECT_DISPATCHER_SIZE)) + (sign * 5 * INDIRECT_DISPATCHER_SIZE) +
								  (operandsize * INDIRECT_DISPATCHER_SIZE)];
}

// ------------------------------------------------------------------------
// Generates a JS instruction that targets the appropriate templated instance of
// the vtlb Indirect Dispatcher.
//

static int GetOperandSizeIndex(int bits)
{
	switch (bits)
	{
		case   8: return 0;
		case  16: return 1;
		case  32: return 2;
		case  64: return 3;
		case 128: return 4;
		jNO_DEFAULT;
	}
	return 0;
}

template <typename GenDirectFn>
static void DynGen_HandlerTest(const GenDirectFn& gen_direct, int mode, int bits, bool sign = false)
{
	const int szidx = GetOperandSizeIndex(bits);
	xForwardJS8 to_handler;
	gen_direct();
	xForwardJump8 done;
	to_handler.SetTarget();
	xFastCall(GetIndirectDispatcherPtr(mode, szidx, sign));
	done.SetTarget();
}

// ------------------------------------------------------------------------
// Same as DynGen_HandlerTest, but the handler is allowed to hit a TLB fault. If it does, the code
// generated by gen_fault runs once the handler returns. That code has to leave the block, the
// loadstore did not happen.
//
template <typename GenDirectFn, typename GenFaultFn>
static void DynGen_HandlerTestWithFault(const GenDirectFn& gen_direct, const GenFaultFn& gen_fault, int mode, int bits, bool sign = false)
{
	const int szidx = GetOperandSizeIndex(bits);
	xForwardJS8 to_handler;
	gen_direct();
	xForwardJump32 done;
	to_handler.SetTarget();

	xMOV(ptr8[&vtlb_recFaultState], static_cast<int>(VTLB_RECFAULT_ARMED));
	xFastCall(GetIndirectDispatcherPtr(mode, szidx, sign));

	// MOV doesn't touch the flags, so we can go back to idle before acting on the comparison.
	xCMP(ptr8[&vtlb_recFaultState], static_cast<int>(VTLB_RECFAULT_PENDING));
	xMOV(ptr8[&vtlb_recFaultState], static_cast<int>(VTLB_RECFAULT_IDLE));
	xForwardJNE32 no_fault;
	gen_fault();
	no_fault.SetTarget();
	done.SetTarget();
}

// ------------------------------------------------------------------------
// Generates the various instances of the indirect dispatchers
// In: arg1reg: vtlb entry, arg2reg: data ptr (if mode >= 64)
// Out: eax: result (if mode < 64)
static void DynGen_IndirectTlbDispatcher(int mode, int bits, bool sign)
{
	// fixup stack
#ifdef _WIN32
	xSUB(rsp, 32 + 8);
#else
	xSUB(rsp, 8);
#endif

	xMOVZX(eax, al);
	if (wordsize != 8)
		xSUB(arg1regd, 0x80000000);
	xSUB(arg1regd, eax);

	// jump to the indirect handler, which is a C++ function.
	// [ecx is address, edx is data]
	sptr table = (sptr)vtlbdata.RWFT[bits][mode];
	if (table == (s32)table)
	{
		xFastCall(ptrNative[(rax * wordsize) + table], arg1reg, arg2reg);
	}
	else
	{
		xLEA(arg3reg, ptr[(void*)table]);
		xFastCall(ptrNative[(rax * wordsize) + arg3reg], arg1reg, arg2reg);
	}

	if (!mode)
	{
		if (bits == 0)
		{
			if (sign)
				xMOVSX(rax, al);
			else
				xMOVZX(rax, al);
		}
		else if (bits == 1)
		{
			if (sign)
				xMOVSX(rax, ax);
			else
				xMOVZX(rax, ax);
		}
		else if (bits == 2)
		{
			if (sign)
				xCDQE();
		}
	}

#ifdef _WIN32
	xADD(rsp, 32 + 8);
#else
	xADD(rsp, 8);
#endif

	xRET();
}

// One-time initialization procedure.  Multiple subsequent calls during the lifespan of the
// process will be ignored.
//
void vtlb_DynGenDispatchers()
{
	m_IndirectDispatchers = xGetAlignedCallTarget();

	// clear the buffer to 0xcc (easier debugging).
	std::memset(m_IndirectDispatchers, 0xcc, INDIRECT_DISPATCHERS_SIZE);

	for (int mode = 0; mode < 2; ++mode)
	{
		for (int bits = 0; bits < 5; ++bits)
		{
			for (int sign = 0; sign < (!mode && bits < 3 ? 2 : 1); sign++)
			{
				xSetPtr(GetIndirectDispatcherPtr(mode, bits, !!sign));
				xSetTextPtr(R5900_TEXTPTR);

				DynGen_IndirectTlbDispatcher(mode, bits, !!sign);
			}
		}
	}

	Perf::any.Register(m_IndirectDispatchers, INDIRECT_DISPATCHERS_SIZE, "TLB Dispatcher");

	xSetPtr(m_IndirectDispatchers + INDIRECT_DISPATCHERS_SIZE);
}

//////////////////////////////////////////////////////////////////////////////////////////
//                            Dynarec Load Implementations
// ------------------------------------------------------------------------
// Recompiled input registers:
//   ecx - source address to read from
//   Returns read value in eax.
static int DynGen_SlowReadNonQuad(u32 bits, bool sign, bool xmm, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	iFlushCall(FLUSH_FULLVTLB);

	DynGen_PrepRegs(addr_reg, -1, bits, xmm);
	DynGen_HandlerTestWithFault([bits, sign]() { DynGen_DirectRead(bits, sign); }, DynGen_TlbExceptionExit, 0, bits, sign && bits < 64);

	int x86_dest_reg;
	if (!xmm)
	{
		x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(eax), eax.GetId());
		xMOV(xRegister64(x86_dest_reg), rax);
	}
	else
	{
		// we shouldn't be loading any FPRs which aren't 32bit..
		// we use MOVD here despite it being floating-point data, because we're going int->float reinterpret.
		pxAssert(bits == 32);
		x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
		xMOVDZX(xRegisterSSE(x86_dest_reg), eax);
	}

	return x86_dest_reg;
}

int vtlb_DynGenReadNonQuad(u32 bits, bool sign, bool xmm, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	pxAssume(bits <= 64);
	EmitRAMReadWait(addr_reg);

	if (!CHECK_FASTMEM || vtlb_IsFaultingPC(pc))
		return DynGen_SlowReadNonQuad(bits, sign, xmm, addr_reg, dest_reg_alloc);

	// This has to be captured before allocating the destination. If the load faults, the old value of
	// that register is still guest state, and the allocator is free to drop it since it gets overwritten.
	const FastmemExceptionInfo exception_info;

	int x86_dest_reg;
	const u8* codeStart;
	const xAddressReg x86addr(addr_reg);
	if (!xmm)
	{
		x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(eax), eax.GetId());
		codeStart = x86Ptr;
		const xRegister64 x86reg(x86_dest_reg);
		switch (bits)
		{
		case 8:
			sign ? xMOVSX(x86reg, ptr8[RFASTMEMBASE + x86addr]) : xMOVZX(xRegister32(x86reg), ptr8[RFASTMEMBASE + x86addr]);
			break;
		case 16:
			sign ? xMOVSX(x86reg, ptr16[RFASTMEMBASE + x86addr]) : xMOVZX(xRegister32(x86reg), ptr16[RFASTMEMBASE + x86addr]);
			break;
		case 32:
			sign ? xMOVSX(x86reg, ptr32[RFASTMEMBASE + x86addr]) : xMOV(xRegister32(x86reg), ptr32[RFASTMEMBASE + x86addr]);
			break;
		case 64:
			xMOV(x86reg, ptr64[RFASTMEMBASE + x86addr]);
			break;

			jNO_DEFAULT
		}
	}
	else
	{
		pxAssert(bits == 32);
		x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
		codeStart = x86Ptr;
		const xRegisterSSE xmmreg(x86_dest_reg);
		xMOVSSZX(xmmreg, ptr32[RFASTMEMBASE + x86addr]);
	}

	const u32 padding = LOADSTORE_PADDING - std::min<u32>(static_cast<u32>(x86Ptr - codeStart), 5);
	for (u32 i = 0; i < padding; i++)
		xNOP();

	vtlb_AddLoadStoreInfo((uptr)codeStart, static_cast<u32>(x86Ptr - codeStart),
		pc, GetAllocatedGPRBitmask(), GetAllocatedXMMBitmask(),
		static_cast<u8>(addr_reg), static_cast<u8>(x86_dest_reg),
		static_cast<u8>(bits), sign, true, xmm, exception_info.info);

	return x86_dest_reg;
}

// ------------------------------------------------------------------------
// Recompiled input registers:
//   ecx - source address to read from
//   Returns read value in eax.
//
// TLB lookup is performed in const, with the assumption that the COP0/TLB will clear the
// recompiler if the TLB is changed.
//
int vtlb_DynGenReadNonQuad_Const(u32 bits, bool sign, bool xmm, u32 addr_const, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	EE::Profiler.EmitConstMem(addr_const);
	EmitRAMReadWait_Const(addr_const);

	int x86_dest_reg;
	auto vmv = vtlbdata.vmap[addr_const >> VTLB_PAGE_BITS];
	if (!vmv.isHandler(addr_const) && !vtlb_IsTlbManagedAddress(addr_const))
	{
		auto ppf = vmv.assumePtr(addr_const);
		if (!xmm)
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(eax), eax.GetId());
			switch (bits)
			{
			case 8:
				sign ? xMOVSX(xRegister64(x86_dest_reg), ptr8[(u8*)ppf]) : xMOVZX(xRegister32(x86_dest_reg), ptr8[(u8*)ppf]);
				break;

			case 16:
				sign ? xMOVSX(xRegister64(x86_dest_reg), ptr16[(u16*)ppf]) : xMOVZX(xRegister32(x86_dest_reg), ptr16[(u16*)ppf]);
				break;

			case 32:
				sign ? xMOVSX(xRegister64(x86_dest_reg), ptr32[(u32*)ppf]) : xMOV(xRegister32(x86_dest_reg), ptr32[(u32*)ppf]);
				break;

			case 64:
				xMOV(xRegister64(x86_dest_reg), ptr64[(u64*)ppf]);
				break;
			}
		}
		else
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
			xMOVSSZX(xRegisterSSE(x86_dest_reg), ptr32[(float*)ppf]);
		}
	}
	else if (vtlb_IsTlbFaultAddress(addr_const) || vtlb_IsTlbManagedAddress(addr_const))
	{
		// This raises a TLB exception, unless the page gets mapped before the code runs (again), which is
		// exactly what an exception handler would do. So we can't do the lookup ahead of time.
		iFlushCall(FLUSH_FULLVTLB);
		xMOV(arg1regd, addr_const);
		x86_dest_reg = DynGen_SlowReadNonQuad(bits, sign, xmm, arg1regd.GetId(), dest_reg_alloc);
	}
	else
	{
		// has to: translate, find function, call function
		u32 paddr = vmv.assumeHandlerGetPAddr(addr_const);

		int szidx = 0;
		switch (bits)
		{
			case  8: szidx = 0; break;
			case 16: szidx = 1; break;
			case 32: szidx = 2; break;
			case 64: szidx = 3; break;
		}

		// Shortcut for the INTC_STAT register, which many games like to spin on heavily.
		if ((bits == 32) && !EmuConfig.Speedhacks.IntcStat && (paddr == INTC_STAT))
		{
			x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(eax), eax.GetId());
			if (!xmm)
			{
				if (sign)
					xMOVSX(xRegister64(x86_dest_reg), ptr32[&psHu32(INTC_STAT)]);
				else
					xMOV(xRegister32(x86_dest_reg), ptr32[&psHu32(INTC_STAT)]);
			}
			else
			{
				xMOVDZX(xRegisterSSE(x86_dest_reg), ptr32[&psHu32(INTC_STAT)]);
			}
		}
		else
		{
			iFlushCall(FLUSH_FULLVTLB);
			xFastCall(vmv.assumeHandlerGetRaw(szidx, false), paddr);

			if (!xmm)
			{
				x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeX86reg(eax), eax.GetId());
				switch (bits)
				{
					// save REX prefix by using 32bit dest for zext
				case 8:
					sign ? xMOVSX(xRegister64(x86_dest_reg), al) : xMOVZX(xRegister32(x86_dest_reg), al);
					break;

				case 16:
					sign ? xMOVSX(xRegister64(x86_dest_reg), ax) : xMOVZX(xRegister32(x86_dest_reg), ax);
					break;

				case 32:
					sign ? xMOVSX(xRegister64(x86_dest_reg), eax) : xMOV(xRegister32(x86_dest_reg), eax);
					break;

				case 64:
					xMOV(xRegister64(x86_dest_reg), rax);
					break;
				}
			}
			else
			{
				x86_dest_reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
				xMOVDZX(xRegisterSSE(x86_dest_reg), eax);
			}
		}
	}

	return x86_dest_reg;
}

static int DynGen_SlowReadQuad(u32 bits, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	iFlushCall(FLUSH_FULLVTLB);

	DynGen_PrepRegs(arg1regd.GetId(), -1, bits, true);
	DynGen_HandlerTestWithFault([bits]() { DynGen_DirectRead(bits, false); }, DynGen_TlbExceptionExit, 0, bits);

	const int reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0); // Handler returns in xmm0
	if (reg >= 0)
		xMOVAPS(xRegisterSSE(reg), xmm0);

	return reg;
}

int vtlb_DynGenReadQuad(u32 bits, int addr_reg, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	pxAssume(bits == 128);
	EmitRAMReadWait(addr_reg);

	if (!CHECK_FASTMEM || vtlb_IsFaultingPC(pc))
		return DynGen_SlowReadQuad(bits, dest_reg_alloc);

	// See vtlb_DynGenReadNonQuad() for why this goes before allocating the destination.
	const FastmemExceptionInfo exception_info;

	const int reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0); // Handler returns in xmm0
	const u8* codeStart = x86Ptr;

	xMOVAPS(xRegisterSSE(reg), ptr128[RFASTMEMBASE + arg1reg]);

	const u32 padding = LOADSTORE_PADDING - std::min<u32>(static_cast<u32>(x86Ptr - codeStart), 5);
	for (u32 i = 0; i < padding; i++)
		xNOP();

	vtlb_AddLoadStoreInfo((uptr)codeStart, static_cast<u32>(x86Ptr - codeStart),
		pc, GetAllocatedGPRBitmask(), GetAllocatedXMMBitmask(),
		static_cast<u8>(arg1reg.GetId()), static_cast<u8>(reg),
		static_cast<u8>(bits), false, true, true, exception_info.info);

	return reg;
}


// ------------------------------------------------------------------------
// TLB lookup is performed in const, with the assumption that the COP0/TLB will clear the
// recompiler if the TLB is changed.
int vtlb_DynGenReadQuad_Const(u32 bits, u32 addr_const, vtlb_ReadRegAllocCallback dest_reg_alloc)
{
	pxAssert(bits == 128);

	EE::Profiler.EmitConstMem(addr_const);
	EmitRAMReadWait_Const(addr_const);

	int reg;
	auto vmv = vtlbdata.vmap[addr_const >> VTLB_PAGE_BITS];
	if (!vmv.isHandler(addr_const) && !vtlb_IsTlbManagedAddress(addr_const))
	{
		void* ppf = reinterpret_cast<void*>(vmv.assumePtr(addr_const));
		reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
		if (reg >= 0)
			xMOVAPS(xRegisterSSE(reg), ptr128[ppf]);
	}
	else if (vtlb_IsTlbFaultAddress(addr_const) || vtlb_IsTlbManagedAddress(addr_const))
	{
		// Can't do the lookup ahead of time, see vtlb_DynGenReadNonQuad_Const().
		iFlushCall(FLUSH_FULLVTLB);
		xMOV(arg1regd, addr_const);
		reg = DynGen_SlowReadQuad(bits, dest_reg_alloc);
	}
	else
	{
		// has to: translate, find function, call function
		u32 paddr = vmv.assumeHandlerGetPAddr(addr_const);

		const int szidx = 4;
		iFlushCall(FLUSH_FULLVTLB);
		xFastCall(vmv.assumeHandlerGetRaw(szidx, 0), paddr);

		reg = dest_reg_alloc ? dest_reg_alloc() : (_freeXMMreg(0), 0);
		xMOVAPS(xRegisterSSE(reg), xmm0);
	}

	return reg;
}

//////////////////////////////////////////////////////////////////////////////////////////
//                            Dynarec Store Implementations

static void DynGen_SlowWrite(u32 sz, bool xmm, int addr_reg, int value_reg)
{
	iFlushCall(FLUSH_FULLVTLB);

	DynGen_PrepRegs(addr_reg, value_reg, sz, xmm);
	DynGen_HandlerTestWithFault([sz]() { DynGen_DirectWrite(sz); }, DynGen_TlbExceptionExit, 1, sz);
}

void vtlb_DynGenWrite(u32 sz, bool xmm, int addr_reg, int value_reg)
{
#ifdef LOG_STORES
	{
		xSUB(rsp, 16 * 16);
		for (u32 i = 0; i < 16; i++)
			xMOVAPS(ptr[rsp + i * 16], xRegisterSSE::GetInstance(i));
		for (const auto& reg : {rbx, rcx, rdx, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15, rbp})
			xPUSH(reg);

		xPUSH(xRegister64(addr_reg));
		xPUSH(xRegister64(value_reg));
		xPUSH(arg1reg);
		xPUSH(arg2reg);
		xMOV(arg1regd, xRegister32(addr_reg));
		if (xmm)
		{
			xSUB(rsp, 32 + 32);
			xMOVAPS(ptr[rsp + 32], xRegisterSSE::GetInstance(value_reg));
			xMOVAPS(ptr[rsp + 48], xRegisterSSE::GetArgRegister(1, 0));
			if (sz < 128)
				xPSHUF.D(xRegisterSSE::GetArgRegister(1, 0), xRegisterSSE::GetInstance(value_reg), 0);
			else
				xMOVAPS(xRegisterSSE::GetArgRegister(1, 0), xRegisterSSE::GetInstance(value_reg));
			xFastCall((void*)LogWriteQuad);
			xMOVAPS(xRegisterSSE::GetArgRegister(1, 0), ptr[rsp + 48]);
			xMOVAPS(xRegisterSSE::GetInstance(value_reg), ptr[rsp + 32]);
			xADD(rsp, 32 + 32);
		}
		else
		{
			xMOV(arg2reg, xRegister64(value_reg));
			if (sz == 8)
				xAND(arg2regd, 0xFF);
			else if (sz == 16)
				xAND(arg2regd, 0xFFFF);
			else if (sz == 32)
				xAND(arg2regd, -1);
			xSUB(rsp, 32);
			xFastCall((void*)LogWrite);
			xADD(rsp, 32);
		}
		xPOP(arg2reg);
		xPOP(arg1reg);
		xPOP(xRegister64(value_reg));
		xPOP(xRegister64(addr_reg));

		for (const auto& reg : {rbp, r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rdx, rcx, rbx})
			xPOP(reg);

		for (u32 i = 0; i < 16; i++)
			xMOVAPS(xRegisterSSE::GetInstance(i), ptr[rsp + i * 16]);
		xADD(rsp, 16 * 16);
	}
#endif

	if (!CHECK_FASTMEM || vtlb_IsFaultingPC(pc))
	{
		DynGen_SlowWrite(sz, xmm, addr_reg, value_reg);
		return;
	}

	const FastmemExceptionInfo exception_info;
	const u8* codeStart = x86Ptr;

	const xAddressReg vaddr_reg(addr_reg);
	if (!xmm)
	{
		switch (sz)
		{
		case 8:
			xMOV(ptr8[RFASTMEMBASE + vaddr_reg], xRegister8(xRegister32(value_reg)));
			break;
		case 16:
			xMOV(ptr16[RFASTMEMBASE + vaddr_reg], xRegister16(value_reg));
			break;
		case 32:
			xMOV(ptr32[RFASTMEMBASE + vaddr_reg], xRegister32(value_reg));
			break;
		case 64:
			xMOV(ptr64[RFASTMEMBASE + vaddr_reg], xRegister64(value_reg));
			break;

			jNO_DEFAULT
		}
	}
	else
	{
		pxAssert(sz == 32 || sz == 128);
		switch (sz)
		{
		case 32:
			xMOVSS(ptr32[RFASTMEMBASE + vaddr_reg], xRegisterSSE(value_reg));
			break;
		case 128:
			xMOVAPS(ptr128[RFASTMEMBASE + vaddr_reg], xRegisterSSE(value_reg));
			break;

			jNO_DEFAULT
		}
	}

	const u32 padding = LOADSTORE_PADDING - std::min<u32>(static_cast<u32>(x86Ptr - codeStart), 5);
	for (u32 i = 0; i < padding; i++)
		xNOP();

	vtlb_AddLoadStoreInfo((uptr)codeStart, static_cast<u32>(x86Ptr - codeStart),
		pc, GetAllocatedGPRBitmask(), GetAllocatedXMMBitmask(),
		static_cast<u8>(addr_reg), static_cast<u8>(value_reg),
		static_cast<u8>(sz), false, false, xmm, exception_info.info);
}


// ------------------------------------------------------------------------
// Generates code for a store instruction, where the address is a known constant.
// TLB lookup is performed in const, with the assumption that the COP0/TLB will clear the
// recompiler if the TLB is changed.
void vtlb_DynGenWrite_Const(u32 bits, bool xmm, u32 addr_const, int value_reg)
{
	EE::Profiler.EmitConstMem(addr_const);

#ifdef LOG_STORES
	{
		xSUB(rsp, 16 * 16);
		for (u32 i = 0; i < 16; i++)
			xMOVAPS(ptr[rsp + i * 16], xRegisterSSE::GetInstance(i));
		for (const auto& reg : { rbx, rcx, rdx, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15, rbp })
			xPUSH(reg);

		xPUSH(xRegister64(value_reg));
		xPUSH(xRegister64(value_reg));
		xPUSH(arg1reg);
		xPUSH(arg2reg);
		xMOV(arg1reg, addr_const);
		if (xmm)
		{
			xSUB(rsp, 32 + 32);
			xMOVAPS(ptr[rsp + 32], xRegisterSSE::GetInstance(value_reg));
			xMOVAPS(ptr[rsp + 48], xRegisterSSE::GetArgRegister(1, 0));
			if (bits < 128)
				xPSHUF.D(xRegisterSSE::GetArgRegister(1, 0), xRegisterSSE::GetInstance(value_reg), 0);
			else
				xMOVAPS(xRegisterSSE::GetArgRegister(1, 0), xRegisterSSE::GetInstance(value_reg));
			xFastCall((void*)LogWriteQuad);
			xMOVAPS(xRegisterSSE::GetArgRegister(1, 0), ptr[rsp + 48]);
			xMOVAPS(xRegisterSSE::GetInstance(value_reg), ptr[rsp + 32]);
			xADD(rsp, 32 + 32);
		}
		else
		{
			xMOV(arg2reg, xRegister64(value_reg));
			if (bits == 8)
				xAND(arg2regd, 0xFF);
			else if (bits == 16)
				xAND(arg2regd, 0xFFFF);
			else if (bits == 32)
				xAND(arg2regd, -1);
			xSUB(rsp, 32);
			xFastCall((void*)LogWrite);
			xADD(rsp, 32);
		}
		xPOP(arg2reg);
		xPOP(arg1reg);
		xPOP(xRegister64(value_reg));
		xPOP(xRegister64(value_reg));

		for (const auto& reg : {rbp, r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rdx, rcx, rbx})
			xPOP(reg);

		for (u32 i = 0; i < 16; i++)
			xMOVAPS(xRegisterSSE::GetInstance(i), ptr[rsp + i * 16]);
		xADD(rsp, 16 * 16);
	}
#endif

	auto vmv = vtlbdata.vmap[addr_const >> VTLB_PAGE_BITS];
	if (!vmv.isHandler(addr_const) && !vtlb_IsTlbManagedAddress(addr_const))
	{
		auto ppf = vmv.assumePtr(addr_const);
		if (!xmm)
		{
			switch (bits)
			{
				case 8:
					xMOV(ptr[(void*)ppf], xRegister8(xRegister32(value_reg)));
					break;

				case 16:
					xMOV(ptr[(void*)ppf], xRegister16(value_reg));
					break;

				case 32:
					xMOV(ptr[(void*)ppf], xRegister32(value_reg));
					break;

				case 64:
					xMOV(ptr64[(void*)ppf], xRegister64(value_reg));
					break;

					jNO_DEFAULT
			}
		}
		else
		{
			switch (bits)
			{
				case 32:
					xMOVSS(ptr[(void*)ppf], xRegisterSSE(value_reg));
					break;

				case 128:
					xMOVAPS(ptr128[(void*)ppf], xRegisterSSE(value_reg));
					break;

					jNO_DEFAULT
			}
		}
	}
	else if (vtlb_IsTlbFaultAddress(addr_const) || vtlb_IsTlbManagedAddress(addr_const))
	{
		// Can't do the lookup ahead of time, see vtlb_DynGenReadNonQuad_Const().
		iFlushCall(FLUSH_FULLVTLB);
		xMOV(arg1regd, addr_const);
		DynGen_SlowWrite(bits, xmm, arg1regd.GetId(), value_reg);
	}
	else
	{
		// has to: translate, find function, call function
		u32 paddr = vmv.assumeHandlerGetPAddr(addr_const);

		int szidx = 0;
		switch (bits)
		{
			case 8:
				szidx = 0;
				break;
			case 16:
				szidx = 1;
				break;
			case 32:
				szidx = 2;
				break;
			case 64:
				szidx = 3;
				break;
			case 128:
				szidx = 4;
				break;
		}

		iFlushCall(FLUSH_FULLVTLB);

		_freeX86reg(arg1regd);
		xMOV(arg1regd, paddr);
		if (bits == 128)
		{
			pxAssert(xmm);
			const xRegisterSSE argreg(xRegisterSSE::GetArgRegister(1, 0));
			_freeXMMreg(argreg.GetId());
			xMOVAPS(argreg, xRegisterSSE(value_reg));
		}
		else if (xmm)
		{
			pxAssert(bits == 32);
			_freeX86reg(arg2regd);
			xMOVD(arg2regd, xRegisterSSE(value_reg));
		}
		else
		{
			_freeX86reg(arg2regd);
			xMOV(arg2reg, xRegister64(value_reg));
		}

		xFastCall(vmv.assumeHandlerGetRaw(szidx, true));
	}
}

//////////////////////////////////////////////////////////////////////////////////////////
//							Extra Implementations

//   ecx - virtual address
//   Returns physical address in eax.
//   Clobbers edx
void vtlb_DynV2P()
{
	xMOV(eax, ecx);
	xAND(ecx, VTLB_PAGE_MASK); // vaddr & VTLB_PAGE_MASK

	xSHR(eax, VTLB_PAGE_BITS);
	xMOV(eax, ptr[xComplexAddress(rdx, vtlbdata.ppmap, rax * 4)]); // vtlbdata.ppmap[vaddr >> VTLB_PAGE_BITS];

	xOR(eax, ecx);
}

void vtlb_DynBackpatchLoadStore(uptr code_address, u32 code_size, u32 guest_pc, u32 guest_addr,
	u32 gpr_bitmask, u32 fpr_bitmask, u8 address_register, u8 data_register,
	u8 size_in_bits, bool is_signed, bool is_load, bool is_xmm, const vtlb_LoadStoreExceptionInfo& exception_info)
{
	static constexpr u32 GPR_SIZE = 8;
	static constexpr u32 XMM_SIZE = 16;

	// on win32, we need to reserve an additional 32 bytes shadow space when calling out to C
#ifdef _WIN32
	static constexpr u32 SHADOW_SIZE = 32;
#else
	static constexpr u32 SHADOW_SIZE = 0;
#endif

#if 0
	DevCon.WriteLn("Backpatching %s at %p[%u] (pc %08X vaddr %08X): Bitmask %08X %08X Addr %u Data %u Size %u Flags %02X %02X",
		is_load ? "load" : "store", (void*)code_address, code_size, guest_pc, guest_addr, gpr_bitmask, fpr_bitmask,
		address_register, data_register, size_in_bits, is_signed, is_load);
#endif

	// Every thunk gets an exception exit. The address which got us here says nothing about the next one:
	// the same loadstore can hit MMIO now, and a page which the guest unmapped later on.
	GuestState guest_state;
	{
		// The exit writes guest registers back from the host registers they were in before the loadstore.
		// For loads, those may have been released since to make room for the destination (which is why
		// they aren't in the bitmasks), but they still have to make it through the handler call.
		guest_state.Deserialize(exception_info.state, exception_info.state_size);
		for (u32 i = 0; i < guest_state.num_gprs; i++)
			gpr_bitmask |= (1u << guest_state.gprs[i].host);
		for (u32 i = 0; i < guest_state.num_xmms; i++)
			fpr_bitmask |= (1u << guest_state.xmms[i].host);
	}

	u8* thunk = recBeginThunk();

	// Work out which registers have to be preserved. The destination of a load is about to be overwritten,
	// so there's no point in restoring it. Unless the load faults, that is: then it never happened, and the
	// register may well be holding guest state which the exception exit is going to write back.
	u32 save_gprs = 0;
	u32 save_fprs = 0;
	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		if ((gpr_bitmask & (1u << i)) && xRegisterBase::IsCallerSaved(i))
			save_gprs |= (1u << i);
	}
	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		if ((fpr_bitmask & (1u << i)) && xRegisterSSE::IsCallerSaved(i))
			save_fprs |= (1u << i);
	}

	u32 restore_gprs = save_gprs;
	u32 restore_fprs = save_fprs;
	if (is_load)
	{
		if (is_xmm)
			restore_fprs &= ~(1u << data_register);
		else
			restore_gprs &= ~(1u << data_register);
	}
	const u32 num_gprs = std::popcount(save_gprs);
	const u32 num_fprs = std::popcount(save_fprs);
	const u32 stack_size = (((num_gprs + 1) & ~1u) * GPR_SIZE) + (num_fprs * XMM_SIZE) + SHADOW_SIZE;

	// Restores the given subset of the saved registers, and releases the stack frame.
	const auto restore_regs = [save_gprs, save_fprs, stack_size](u32 gprs, u32 fprs) {
		if (stack_size == 0)
			return;

		u32 stack_offset = SHADOW_SIZE;
		for (u32 i = 0; i < iREGCNT_XMM; i++)
		{
			if (!(save_fprs & (1u << i)))
				continue;

			if (fprs & (1u << i))
				xMOVAPS(xRegisterSSE(i), ptr128[rsp + stack_offset]);
			stack_offset += XMM_SIZE;
		}

		for (u32 i = 0; i < iREGCNT_GPR; i++)
		{
			if (!(save_gprs & (1u << i)))
				continue;

			if (gprs & (1u << i))
				xMOV(xRegister64(i), ptr64[rsp + stack_offset]);
			stack_offset += GPR_SIZE;
		}

		xADD(rsp, stack_size);
	};

	// save regs
	if (stack_size > 0)
	{
		xSUB(rsp, stack_size);

		u32 stack_offset = SHADOW_SIZE;
		for (u32 i = 0; i < iREGCNT_XMM; i++)
		{
			if (save_fprs & (1u << i))
			{
				xMOVAPS(ptr128[rsp + stack_offset], xRegisterSSE(i));
				stack_offset += XMM_SIZE;
			}
		}

		for (u32 i = 0; i < iREGCNT_GPR; i++)
		{
			if (save_gprs & (1u << i))
			{
				xMOV(ptr64[rsp + stack_offset], xRegister64(i));
				stack_offset += GPR_SIZE;
			}
		}
	}

	// Runs instead of the rest of the thunk when the handler hit a TLB fault. Gets every host register
	// back to how the loadstore found it, since that's what the guest state was captured against.
	const auto gen_fault = [&]() {
		restore_regs(save_gprs, save_fprs);
		guest_state.EmitWriteback();
		recEmitTlbExceptionExit(guest_pc, exception_info.is_delay_slot, exception_info.block_cycles);
	};

	if (is_load)
	{
		DynGen_PrepRegs(address_register, -1, size_in_bits, is_xmm);

		const auto gen_direct = [size_in_bits, is_signed]() { DynGen_DirectRead(size_in_bits, is_signed); };
		DynGen_HandlerTestWithFault(gen_direct, gen_fault, 0, size_in_bits, is_signed && size_in_bits <= 32);

		if (size_in_bits == 128)
		{
			if (data_register != xmm0.GetId())
				xMOVAPS(xRegisterSSE(data_register), xmm0);
		}
		else
		{
			if (is_xmm)
			{
				xMOVDZX(xRegisterSSE(data_register), rax);
			}
			else
			{
				if (data_register != eax.GetId())
					xMOV(xRegister64(data_register), rax);
			}
		}
	}
	else
	{
		if (address_register != arg1reg.GetId())
			xMOV(arg1regd, xRegister32(address_register));

		if (size_in_bits == 128)
		{
			const xRegisterSSE argreg(xRegisterSSE::GetArgRegister(1, 0));
			if (data_register != argreg.GetId())
				xMOVAPS(argreg, xRegisterSSE(data_register));
		}
		else
		{
			if (is_xmm)
			{
				xMOVD(arg2reg, xRegisterSSE(data_register));
			}
			else
			{
				if (data_register != arg2reg.GetId())
					xMOV(arg2reg, xRegister64(data_register));
			}
		}

		DynGen_PrepRegs(address_register, data_register, size_in_bits, is_xmm);

		const auto gen_direct = [size_in_bits]() { DynGen_DirectWrite(size_in_bits); };
		DynGen_HandlerTestWithFault(gen_direct, gen_fault, 1, size_in_bits);
	}

	// restore regs
	restore_regs(restore_gprs, restore_fprs);

	xJMP((void*)(code_address + code_size));

	recEndThunk();

	// backpatch to a jump to the slowmem handler
	x86Ptr = (u8*)code_address;
	xJMP(thunk);

	// fill the rest of it with nops, if any
	pxAssertRel(static_cast<u32>((uptr)x86Ptr - code_address) <= code_size, "Overflowed when backpatching");
	for (u32 i = static_cast<u32>((uptr)x86Ptr - code_address); i < code_size; i++)
		xNOP();
}
