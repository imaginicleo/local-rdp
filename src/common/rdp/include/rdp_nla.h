#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lrdp::rdp::nla {

/// Extracts raw SubjectPublicKey bytes from a DER-encoded X.509 certificate (MS-CSSP 3.1.5).
bool extractSubjectPublicKeyFromDerCert(const uint8_t* derCert, size_t len, std::vector<uint8_t>& outPubKey);

/// Runs full CredSSP v5/v6 + NTLMv2 authentication over an already-upgraded TLS stream.
/// Supports both raw NTLM tokens and SPNEGO-wrapped NTLM tokens (used by Windows 11 mstsc.exe).
bool authenticateCredSSP(
    const std::function<bool(uint8_t* dst, size_t len)>& readExact,
    const std::function<bool(const uint8_t* src, size_t len)>& writeAll,
    const std::vector<uint8_t>& serverPubKey,
    const std::string& expectedUser,
    const std::string& expectedPass,
    std::string& outUser,
    std::string& outDomain,
    std::string& outErr);

} // namespace lrdp::rdp::nla
