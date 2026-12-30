#pragma once
// Provision the private controller identity at boot and derive the owner key on demand.
class ManagementIdentity { // Hold a separate device identity across settings changes, recovery and dashboard updates.
 public:
  static void prepare() { // Called once before ADC, Wi-Fi and BLE start. Never provision on a web request.
    if (!sdCardOnline || cardMaintenanceBlocksWrites() || strlen(managementOwnerHex)!=130U) return; // Boot owns the mounted card before workers start.
    if (SD_MMC.exists(keyPath())) return; // Never truncate a previous or damaged identity.
    if (!SD_MMC.exists("/private") && !SD_MMC.mkdir("/private")) return; // Keep the key outside root downloads and settings backups.
    const char *temp="/private/solstice-mgmt.tmp"; // One private temporary record for power-loss-safe first enrollment.
    Record record; // Wipe temporary key bytes automatically on every exit.
    if (SD_MMC.exists(temp) && !readRecord(temp,record)) { // An incomplete first enrollment has never authorized private operations.
      const char *interrupted="/private/solstice-mgmt.interrupted"; // Retain the original bytes outside public downloads.
      if (SD_MMC.exists(interrupted) || !SD_MMC.rename(temp,interrupted)) return; // Never overwrite an earlier artifact or create a new key if preservation fails.
      mbedtls_platform_zeroize(&record,sizeof(record)); // Do not reuse a scalar from an invalid or partially read record.
    } // A complete temporary record still resumes with the same identity.
    if (!SD_MMC.exists(temp)) { // A genuine first boot or preserved failed attempt needs independent device entropy.
      bootloader_random_enable(); // Enable hardware entropy before radio and ADC services start.
      for (unsigned attempt=0; attempt<4 && !validScalar(record.scalar); ++attempt) esp_fill_random(record.scalar,32); // Bound startup even if the entropy source fails.
      bootloader_random_disable(); // Release the ADC before any other subsystem starts.
      if (!validScalar(record.scalar) || mbedtls_sha256(record.scalar,32,record.check,0)!=0) return; // Decline invalid key material.
      int fd = ::open("/sdcard/private/solstice-mgmt.tmp", O_CREAT|O_EXCL|O_WRONLY, 0600); // Never truncate a file after a failed existence check.
      if (fd<0) return; // A full or unavailable card leaves private operations disabled.
      const bool written = ::write(fd,&record,sizeof(record))==static_cast<ssize_t>(sizeof(record)) && ::fsync(fd)==0; // Flush the complete record.
      const bool closed = ::close(fd)==0; // Always release the handle before checking the temporary copy.
      Record verified; // Retain both copies only for this readback check.
      if (!written || !closed || !readRecord(temp,verified) || memcmp(record.scalar,verified.scalar,32)) { SD_MMC.remove(temp); return; } // Remove only our failed new attempt.
    } // A read-back match permits one atomic rename into the reserved path.
    if (!SD_MMC.exists(keyPath())) SD_MMC.rename(temp,keyPath()); // Never authorize until derive() validates the final file.
  }
  static bool derive(uint8_t key[32], uint8_t board[65]) { // Derive once on the web worker outside the live-control lock.
    if (strlen(managementOwnerHex) != 130U) return false; // Refuse an unstaged or truncated public key.
    uint8_t owner[65]{}; // Decode only a complete uncompressed P-256 point.
    for (size_t i=0; i<sizeof(owner); ++i) { // Require the exact lower-case hexadecimal representation from the builder.
      const int hi = digit(managementOwnerHex[2*i]), lo = digit(managementOwnerHex[2*i+1]); // Check both nibbles.
      if (hi < 0 || lo < 0) return false; // Invalid staged data cannot select an alternate owner.
      owner[i] = static_cast<uint8_t>(hi*16 + lo); // Store one public byte.
    }
    Record device; // Erase the controller scalar when the exchange ends.
    { HistoryStorageGuard guard(500); // Never hold the card during elliptic curve operations.
      if (owner[0]!=4 || !guard.acquired() || !sdCardOnline || cardMaintenanceBlocksWrites() || !readRecord(keyPath(),device)) return false; // Never fall back to a retired credential.
    } // The web worker releases control state before entering this method.
    size_t length=0; bool ok=true; // Require exact uncompressed point lengths.
    mbedtls_ecp_group group; mbedtls_ecp_group_init(&group); // Use the SDK P-256 implementation.
    mbedtls_mpi scalar; mbedtls_mpi_init(&scalar); // Allocate the device scalar only during derivation.
    mbedtls_ecp_point point, peer; mbedtls_ecp_point_init(&point); mbedtls_ecp_point_init(&peer); // Temporary device and client points.
    ok = ok && !mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_mpi_read_binary(&scalar,device.scalar,sizeof(device.scalar)); // Load the dedicated private scalar.
    mbedtls_platform_zeroize(device.scalar,sizeof(device.scalar)); // Clear the raw copy immediately.
    ok = ok && !mbedtls_ecp_check_privkey(&group,&scalar) && !mbedtls_ecp_point_read_binary(&group,&peer,owner,sizeof(owner)) && !mbedtls_ecp_check_pubkey(&group,&peer); // Check both keys on the selected curve.
    ok = ok && !mbedtls_ecp_mul(&group,&point,&scalar,&group.G,randomBytes,nullptr) && !mbedtls_ecp_point_write_binary(&group,&point,MBEDTLS_ECP_PF_UNCOMPRESSED,&length,board,65) && length==65; // Expose only the stable public point for pairing.
    uint8_t shared[65]{}; // The X coordinate is the standard ECDH input to HKDF.
    ok = ok && !mbedtls_ecp_mul(&group,&point,&scalar,&peer,randomBytes,nullptr) && !mbedtls_ecp_point_write_binary(&group,&point,MBEDTLS_ECP_PF_UNCOMPRESSED,&length,shared,sizeof(shared)) && length==65; // Use blinded multiplication for the shared point.
    mbedtls_ecp_point_free(&peer); mbedtls_ecp_point_free(&point); mbedtls_mpi_free(&scalar); mbedtls_ecp_group_free(&group); // Release every allocation even on failure.
    static const uint8_t salt[]="Solstice management P256 v1"; // Domain separation from every dashboard and router operation.
    uint8_t prk[32]{},info[131]{}; memcpy(info,owner,65); memcpy(info+65,board,65); info[130]=1; // HKDF-SHA256 expand block 1 binds both public identities.
    const mbedtls_md_info_t *sha=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256); // Use the same primitive as the request proofs.
    ok = ok && sha && !mbedtls_md_hmac(sha,salt,sizeof(salt)-1,shared+1,32,prk) && !mbedtls_md_hmac(sha,prk,sizeof(prk),info,sizeof(info),key); // Extract and expand exactly one 32-byte key.
    mbedtls_platform_zeroize(shared,sizeof(shared)); mbedtls_platform_zeroize(prk,sizeof(prk)); // Erase intermediate key material.
    return ok; // Only a completed derivation enables the private API.
  }
 private:
  struct alignas(4) Record { // Keep the 32-byte key and corruption check in the private directory.
    uint8_t scalar[32]{},check[32]{}; // The check detects short writes and card corruption.
    ~Record() { mbedtls_platform_zeroize(this,sizeof(*this)); } // Clear both arrays when the temporary goes out of scope.
  };
  static const char *keyPath() { return "/private/solstice-mgmt.p256"; } // No public file route accepts a subdirectory.
  static bool readRecord(const char *path,Record &record) { // Accept only a checked, exact-length record.
    File file = SD_MMC.open(path,FILE_READ); // First boot or the first signed management request only.
    uint8_t check[32]{}; // Verify integrity before using a scalar as a device identity.
    return file && file.size()==sizeof(record) && file.read(reinterpret_cast<uint8_t *>(&record),sizeof(record))==sizeof(record) && validScalar(record.scalar) && mbedtls_sha256(record.scalar,32,check,0)==0 && !memcmp(check,record.check,32); // A torn file cannot create a new pairing.
  }
  static int digit(char c) { return c>='0' && c<='9' ? c-'0' : c>='a' && c<='f' ? c-'a'+10 : -1; } // Accept canonical hexadecimal only.
  static int randomBytes(void *, unsigned char *out, size_t count) { esp_fill_random(out,count); return 0; } // Provide SDK scalar blinding.
  static bool validScalar(const uint8_t *key) { // Require 1 <= d < order for NIST P-256.
    static const uint8_t order[32]={0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xbc,0xe6,0xfa,0xad,0xa7,0x17,0x9e,0x84,0xf3,0xb9,0xca,0xc2,0xfc,0x63,0x25,0x51}; // Big-endian group order.
    uint8_t any=0; for (size_t i=0; i<32; ++i) any |= key[i]; // Detect the zero scalar.
    return any && memcmp(key,order,32)<0; // Reject out-of-range material on both generation and load.
  }
};
