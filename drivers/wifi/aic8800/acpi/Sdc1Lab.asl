/*
 * Offline SDC1 resource validation. Not linked into firmware. Neither the
 * controller nor its two fixed child functions are reported as present.
 * Deliberately no _HID, _CID, resource methods that write hardware, or GPIO
 * placeholders. Assign a legitimate vendor _HID before any deployment work.
 */
DefinitionBlock ("", "SSDT", 2, "OPI4PR", "SDC1LAB", 0x00000001)
{
    Scope (\_SB)
    {
        Device (SDC1)
        {
            Name (_STA, Zero)
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x04021000, 0x00001000)
                // SDC1 DT SPI 162 -> ARM GIC INTID/GSIV 194.
                // No wake declaration until the ACPI wake path is validated.
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 194 }
            })

            Device (SDF1)
            {
                Name (_STA, Zero)
                Name (_ADR, 0x00000001) // slot 0, function 1; Linux C8A1:0082
                Name (_RMV, Zero)
            }

            Device (SDF2)
            {
                Name (_STA, Zero)
                Name (_ADR, 0x00000002) // slot 0, function 2; Linux C8A1:0182
                Name (_RMV, Zero)
            }
        }
    }
}
