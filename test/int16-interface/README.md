# int16-interface

Metal lets a vertex function read `short`/`ushort` attributes, pass `short` varyings, and a fragment function return
`ushort` colors for 16-bit integer attachments. Vulkan allows 16-bit integer Input and Output variables only with the
storageInputOutput16 feature (VUID-RuntimeSpirv-storageInputOutput16-11162), which many devices, lavapipe among them,
lack. Iridium declares every 16-bit integer stage interface variable as the 32-bit integer type with the same number of
components and converts the value where it is loaded or stored: a signed one is sign-extended, an unsigned one
zero-extended. A color output takes its signedness from the type the AIR descriptor names, so a `ushort4` color is a
`uint4` output, the numeric type a UINT attachment needs; a vertex attribute keeps the signedness of its format, as
16-bit floats already did (test/half-interface).

The check translates an authored vertex function with a `ushort2` attribute and a `short2` varying and a fragment
function with a flat `short2` input and a `ushort4` color. It validates both modules for Vulkan 1.3 and expects no
Input or Output variable of a 16-bit integer type, the conversions at the interface, and the Flat decoration.
