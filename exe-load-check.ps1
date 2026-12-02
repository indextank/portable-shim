# Tell whether Windows will actually load the version.dll that sits next to an
# executable. Dot-sourced by apply.ps1, verify-after-restart.ps1 and the tests.
#
# The loader maps the local version.dll only when all of this holds:
#   - the program is x64        (the shim is a 64-bit DLL)
#   - it imports VERSION.dll    (nothing else makes the loader look for it)
#   - its DependentLoadFlags (the /DEPENDENTLOADFLAG linker option) are 0 or include
#     LOAD_LIBRARY_SEARCH_APPLICATION_DIR (0x200). With 0x800 (LOAD_LIBRARY_SEARCH_SYSTEM32)
#     Windows resolves the import DLLs from System32 only and silently ignores the
#     local copy - WorkBuddy.exe 5.11.3 is linked this way.

function Get-ExeShimSupport {
    param([Parameter(Mandatory = $true)][string]$Path)

    $result = [pscustomobject]@{
        Exe = $Path
        Name = [IO.Path]::GetFileName($Path)
        Machine = $null
        ImportsVersionDll = $false
        DependentLoadFlags = $null
        Supported = $false
        Reason = ''
    }

    $stream = $null
    try {
        $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read,
                                  ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        $reader = New-Object IO.BinaryReader($stream)

        if ($reader.ReadUInt16() -ne 0x5A4D) { throw 'not a PE executable' }
        $stream.Position = 0x3C
        $pe = $reader.ReadInt32()
        $stream.Position = $pe
        if ($reader.ReadUInt32() -ne 0x00004550) { throw 'not a PE executable' }
        $machine = $reader.ReadUInt16()
        $sectionCount = $reader.ReadUInt16()
        $stream.Position = $pe + 20                  # IMAGE_FILE_HEADER.SizeOfOptionalHeader
        $optionalSize = $reader.ReadUInt16()
        $stream.Position = $pe + 24                  # optional header
        switch ($reader.ReadUInt16()) {
            0x20B { $directories = $pe + 24 + 112; $flagsField = 0x4E }   # PE32+
            0x10B { $directories = $pe + 24 + 96;  $flagsField = 0x42 }   # PE32
            default { throw 'unknown optional header format' }
        }

        # Section table, to convert RVAs into file offsets.
        $sections = @{}
        $stream.Position = $pe + 24 + $optionalSize
        for ($i = 0; $i -lt $sectionCount; $i++) {
            $null = $reader.ReadBytes(8)             # Name
            $virtualSize = $reader.ReadUInt32(); $virtualAddress = $reader.ReadUInt32()
            $rawSize = $reader.ReadUInt32(); $rawPointer = $reader.ReadUInt32()
            $null = $reader.ReadBytes(16)
            $sections[$virtualAddress] = @{ Length = [Math]::Max($virtualSize, $rawSize); Pointer = $rawPointer }
        }
        function ConvertTo-Offset([uint32]$rva) {
            foreach ($base in @($sections.Keys)) {
                if ($rva -ge $base -and $rva -lt ([int64]$base + $sections[$base].Length)) {
                    return ([int64]$rva - [int64]$base) + $sections[$base].Pointer
                }
            }
            throw ('RVA 0x{0:X} is outside the sections' -f $rva)
        }
        function Read-AsciiZ([int64]$fileOffset) {
            $stream.Position = $fileOffset
            $chars = New-Object System.Collections.Generic.List[char]
            for ($i = 0; $i -lt 260; $i++) {
                $b = $reader.ReadByte()
                if ($b -eq 0) { break }
                $chars.Add([char]$b)
            }
            return -join $chars
        }

        # Import directory: collect the imported DLL names.
        $stream.Position = $directories + 1 * 8         # IMAGE_DIRECTORY_ENTRY_IMPORT
        $importRva = $reader.ReadUInt32()
        $null = $reader.ReadUInt32()
        if ($importRva -ne 0) {
            $position = ConvertTo-Offset $importRva
            for ($i = 0; $i -lt 512; $i++) {
                $stream.Position = $position
                $firstThunk = $reader.ReadUInt32()
                $null = $reader.ReadUInt32(); $null = $reader.ReadUInt32()
                $nameRva = $reader.ReadUInt32()
                $null = $reader.ReadUInt32()
                if ($firstThunk -eq 0 -and $nameRva -eq 0) { break }
                if ($nameRva -ne 0 -and (Read-AsciiZ (ConvertTo-Offset $nameRva)) -ieq 'VERSION.dll') {
                    $result.ImportsVersionDll = $true
                }
                $position += 20
            }
        }

        # Load configuration directory: DependentLoadFlags.
        $stream.Position = $directories + 10 * 8        # IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG
        $configRva = $reader.ReadUInt32()
        $configSize = $reader.ReadUInt32()
        if ($configRva -ne 0 -and $configSize -gt ($flagsField + 1)) {
            $stream.Position = (ConvertTo-Offset $configRva) + $flagsField
            $result.DependentLoadFlags = $reader.ReadUInt16()
        }
        $stream.Dispose()
        $stream = $null
    } catch {
        if ($stream) { $stream.Dispose() }
        $result.Reason = 'unreadable - ' + $_.Exception.Message
        return $result
    }

    $result.Machine = switch ($machine) {
        0x8664 { 'x64' } 0x14C { 'x86' } 0xAA64 { 'ARM64' } default { '0x{0:X}' -f $machine }
    }
    $result.Reason =
        if ($machine -ne 0x8664) { "$($result.Machine) program; the shim is a 64-bit DLL" }
        elseif (-not $result.ImportsVersionDll) { 'no static VERSION.dll import; nothing loads the shim' }
        elseif ($null -ne $result.DependentLoadFlags -and $result.DependentLoadFlags -ne 0 -and
                ($result.DependentLoadFlags -band 0x200) -eq 0) {
            'DependentLoadFlags=0x{0:X}: import DLLs are resolved without the application directory, so the local version.dll is ignored' -f $result.DependentLoadFlags
        } else { '' }
    $result.Supported = ($result.Reason -eq '')
    return $result
}
