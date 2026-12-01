#Requires -Version 5.1
#Requires -RunAsAdministrator

$ErrorActionPreference = "Stop"

function Get-PasswordHash([Security.SecureString]$Password, [byte[]]$Salt) {
    $buffer = [Runtime.InteropServices.Marshal]::SecureStringToGlobalAllocUnicode($Password)
    $characters = New-Object char[] $Password.Length
    try {
        [Runtime.InteropServices.Marshal]::Copy($buffer, $characters, 0, $characters.Length)
        $bytes = [Text.Encoding]::UTF8.GetBytes($characters)
        $derive = [Security.Cryptography.Rfc2898DeriveBytes]::new(
            $bytes, $Salt, 600000, [Security.Cryptography.HashAlgorithmName]::SHA256)
        return [BitConverter]::ToString($derive.GetBytes(32)).Replace("-", "").ToLowerInvariant()
    }
    finally {
        if ($derive) { $derive.Dispose() }
        if ($bytes) { [Array]::Clear($bytes, 0, $bytes.Length) }
        [Array]::Clear($characters, 0, $characters.Length)
        [Runtime.InteropServices.Marshal]::ZeroFreeGlobalAllocUnicode($buffer)
    }
}

$password = Read-Host "New MicArray developer password" -AsSecureString
try {
    if ($password.Length -eq 0) { throw "Enter a nonempty password." }
    $confirmation = Read-Host "Confirm developer password" -AsSecureString
    $salt = New-Object byte[] 16
    $random = [Security.Cryptography.RandomNumberGenerator]::Create()
    $random.GetBytes($salt)
    $hash = Get-PasswordHash $password $salt
    if ($hash -cne (Get-PasswordHash $confirmation $salt)) { throw "The passwords do not match." }

    $saltHex = [BitConverter]::ToString($salt).Replace("-", "").ToLowerInvariant()
    $registry = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
        [Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    $key = $registry.CreateSubKey("SOFTWARE\MicArray\MicArray\developer")
    $key.SetValue("credential", "v1:${saltHex}:${hash}", [Microsoft.Win32.RegistryValueKind]::String)
    Write-Host "Developer password configured for this computer."
}
finally {
    if ($key) { $key.Dispose() }
    if ($registry) { $registry.Dispose() }
    if ($random) { $random.Dispose() }
    if ($confirmation) { $confirmation.Dispose() }
    $password.Dispose()
}
