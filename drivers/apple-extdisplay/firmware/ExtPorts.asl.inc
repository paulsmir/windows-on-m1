// SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
// USB-C ports that Windows owns, in Scope (\_SB).  m1n1 says which (its owner mark), and Mu
// publishes the mark and the resources in the SSDT "EXTNAMES".  Without that table no device
// here exists.  The form is the one UrsCx expects: tools/usb/gen_usb_acpi.py.
External (\_SB.XOWN, IntObj)    // 0x5458ppPP, bit n of PP: port n belongs to Windows
External (\_SB.XUR0, BuffObj)
External (\_SB.XUR1, BuffObj)

// One if Windows owns port Arg0
Method (XTPO, 1, NotSerialized)
{
    If (CondRefOf (\_SB.XOWN))
    {
        Return ((\_SB.XOWN >> Arg0) & One)
    }
    Return (Zero)
}

Device (USB0)
{
    Name (_HID, "APPL0007")
    Name (_UID, Zero)
    Name (_CCA, One)
    Method (_CRS, 0, NotSerialized)
    {
        If (CondRefOf (\_SB.XUR0)) { Return (\_SB.XUR0) }
        Return (Buffer (0x02) { 0x79, 0x00 })  // none
    }
    Method (_STA, 0, NotSerialized)
    {
        If (CondRefOf (\_SB.XUR0)) { Return (0x0F) }
        Return (Zero)
    }
    Device (HST0)
    {
        Name (_ADR, Zero)
        Device (RHUB)
        {
            Name (_ADR, Zero)
            Device (PRT1)
            {
                Name (_ADR, One)
                Name (_UPC, Package (0x04) { 0x01, 0x09, Zero, Zero })
            }
        }
    }
}

Device (USB1)
{
    Name (_HID, "APPL0007")
    Name (_UID, One)
    Name (_CCA, One)
    Method (_CRS, 0, NotSerialized)
    {
        If (CondRefOf (\_SB.XUR1)) { Return (\_SB.XUR1) }
        Return (Buffer (0x02) { 0x79, 0x00 })  // none
    }
    Method (_STA, 0, NotSerialized)
    {
        If (CondRefOf (\_SB.XUR1)) { Return (0x0F) }
        Return (Zero)
    }
    Device (HST0)
    {
        Name (_ADR, Zero)
        Device (RHUB)
        {
            Name (_ADR, Zero)
            Device (PRT1)
            {
                Name (_ADR, One)
                Name (_UPC, Package (0x04) { 0x01, 0x09, Zero, Zero })
            }
        }
    }
}
