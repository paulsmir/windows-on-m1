// SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
// External display pipes, inside the GPU's device.  Rows and addresses come from the SSDT
// "EXTNAMES" that Mu builds from the device tree.  Without it nothing here has an effect.
External (\_SB.XPRS, BuffObj)   // rows of all pipes that Windows owns
External (\_SB.XPWR, PkgObj)    // [pipe - 1]: power word with the reset of its processor, or 0

// The device's own resources Arg0, with the rows of the pipes behind them
Method (XADD, 1, Serialized)
{
    If (CondRefOf (\_SB.XPRS))
    {
        Return (ConcatenateResTemplate (Arg0, \_SB.XPRS))
    }
    Return (Arg0)
}

// Reset pulse for the processor of pipe Arg0 (1 = the first external one).  One only if the
// pulse was seen and is over.  Steps: m1n1 pmgr_reset_device, E1_OWNERSHIP.md section 5.
// Bits: 7:4 actual state, 9:8 history (write as zero), 10 device disabled, 31 reset.
Method (DRST, 1, Serialized)
{
    If (!CondRefOf (\_SB.XPWR)) { Return (Zero) }
    If ((Arg0 == Zero) || (Arg0 > SizeOf (\_SB.XPWR))) { Return (Zero) }
    Local0 = DerefOf (\_SB.XPWR [(Arg0 - One)])
    If (Local0 == Zero) { Return (Zero) }
    OperationRegion (PWRR, SystemMemory, Local0, 0x04)
    Field (PWRR, DWordAcc, NoLock, Preserve) { PWRD, 32 }

    Local1 = PWRD
    If ((Local1 & 0xF0) != 0xF0) { Return (Zero) }
    Local1 = PWRD
    PWRD = ((Local1 & 0xFFFFFCFF) | 0x00000400)
    Local1 = PWRD
    PWRD = ((Local1 & 0xFFFFFCFF) | 0x80000000)
    Local2 = PWRD
    Stall (0x0A)
    Local1 = PWRD
    PWRD = (Local1 & 0x7FFFFCFF)
    Local1 = PWRD
    PWRD = (Local1 & 0xFFFFF8FF)
    Local1 = PWRD
    If (((Local2 & 0x80000000) != Zero) && ((Local1 & 0x800004F0) == 0xF0)) { Return (One) }
    Return (Zero)
}
