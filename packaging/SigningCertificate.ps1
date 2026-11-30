<#
.SYNOPSIS
  Dot-sourced by packaging/sign-artifacts.ps1 and scripts/build_release.ps1
  (LOW-26): makes a .pfx usable by signtool WITHOUT its password on any
  command line.

.DESCRIPTION
  signtool has no way to read a PFX password from stdin or a file: `/p` puts
  it in the process command line, which any process of the same user (and an
  administrator's) can read while signtool runs, and Inno Setup's SignTool
  line would carry it too. Instead the PFX is opened in this PowerShell
  process (the password only ever in memory, read from
  KHENSU_SIGN_PFX_PASSWORD), imported into the current user's "My" store for
  the run, and signtool signs by thumbprint (`/sha1`). Remove-KhensuSigningPfx
  takes the certificate out of the store and deletes its persisted private
  key again; call it in a `finally`.

  Residual risk: while the run lasts the key sits in the user's certificate
  store, usable (not exportable) by other processes of the same user. A
  certificate kept in the store, an HSM token or a cloud signer (signtool
  /dlib, e.g. Azure Trusted Signing; KHENSU_SIGN_THUMBPRINT / KHENSU_SIGN_COMMAND)
  avoids having a key file at all and is preferred for releases.
#>

function Import-KhensuSigningPfx([string]$PfxPath) {
    if (-not $env:KHENSU_SIGN_PFX_PASSWORD) { throw "Set KHENSU_SIGN_PFX_PASSWORD for the PFX." }
    if (-not (Test-Path -LiteralPath $PfxPath)) { throw "PFX not found: $PfxPath" }
    $flags = [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::UserKeySet -bor
             [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::PersistKeySet
    $cert = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new(
        (Resolve-Path -LiteralPath $PfxPath).ProviderPath, $env:KHENSU_SIGN_PFX_PASSWORD, $flags)
    if (-not $cert.HasPrivateKey) { throw "The PFX holds no private key: $PfxPath" }
    $store = [System.Security.Cryptography.X509Certificates.X509Store]::new("My", "CurrentUser")
    $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
    try {
        # Already there (a certificate the user keeps in the store): sign with
        # it and leave it in place afterwards.
        $existing = $store.Certificates.Find(
            [System.Security.Cryptography.X509Certificates.X509FindType]::FindByThumbprint, $cert.Thumbprint, $false)
        $added = $existing.Count -eq 0
        if ($added) { $store.Add($cert) }
    } finally {
        $store.Close()
    }
    [pscustomobject]@{ Thumbprint = $cert.Thumbprint; Certificate = $cert; Added = $added }
}

function Remove-KhensuSigningPfx($Imported) {
    if ($null -eq $Imported -or -not $Imported.Added) { return }
    $cert = $Imported.Certificate
    $store = [System.Security.Cryptography.X509Certificates.X509Store]::new("My", "CurrentUser")
    try {
        $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
        $store.Remove($cert)
    } catch {
        Write-Warning "could not remove the signing certificate $($cert.Thumbprint) from CurrentUser\My: $_"
    } finally {
        $store.Close()
    }
    # PersistKeySet left the private key in the user's key store: delete it.
    try {
        $key = [System.Security.Cryptography.X509Certificates.RSACertificateExtensions]::GetRSAPrivateKey($cert)
        if ($null -eq $key) {
            $key = [System.Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($cert)
        }
        if ($key -is [System.Security.Cryptography.RSACng] -or $key -is [System.Security.Cryptography.ECDsaCng]) {
            $key.Key.Delete()
        } elseif ($key -is [System.Security.Cryptography.RSACryptoServiceProvider]) {
            $key.PersistKeyInCsp = $false
            $key.Clear()
        }
    } catch {
        Write-Warning "could not delete the signing key of $($cert.Thumbprint): $_"
    }
    $cert.Dispose()
}
