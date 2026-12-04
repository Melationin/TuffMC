#pragma once
// 协议 775 加密与在线认证原语（仅属于 tuff_protocol，严禁被 tuff_core 引入）：
//   - AES-128-CFB8 流密码（对齐 Java Cipher("AES/CFB8/NoPadding") 单字节反馈）
//   - SHA-1 与 Minecraft 有符号补码十六进制摘要（对齐 Crypt.digestData）
//   - RSA-1024 密钥生成、X.509 SubjectPublicKeyInfo DER 编解码与 PKCS#1 v1.5 加解密
//   - Mojang sessionserver hasJoined HTTP 验证回调及可注入 mock 接口
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::net::crypto {

/// 从操作系统 CSPRNG 填充随机字节。
void secureRandomBytes(std::span<std::uint8_t> out);

/// 自包含 C++20 AES-128-CFB8 流密码（1 字节反馈，IV 初始等于 16 字节密钥或显式指定）。
class Aes128Cfb8 {
public:
  explicit Aes128Cfb8(std::span<const std::uint8_t, 16> key);
  Aes128Cfb8(std::span<const std::uint8_t, 16> key,
             std::span<const std::uint8_t, 16> iv);

  void encryptInPlace(std::span<std::uint8_t> data);
  void decryptInPlace(std::span<std::uint8_t> data);

  std::vector<std::uint8_t> encrypt(std::span<const std::uint8_t> data);
  std::vector<std::uint8_t> decrypt(std::span<const std::uint8_t> data);

private:
  void expandKey(std::span<const std::uint8_t, 16> key);
  std::uint8_t keystreamByte();

  std::array<std::uint32_t, 44> roundKeys_{};
  std::array<std::uint8_t, 16> iv_{};
};

/// 计算单段或多段输入字节流的 SHA-1 摘要（20 字节大端）。
std::array<std::uint8_t, 20> sha1(std::span<const std::uint8_t> data);
std::array<std::uint8_t, 20>
sha1Parts(std::initializer_list<std::span<const std::uint8_t>> parts);

/// 将 20 字节 SHA-1 摘要按 Java `new BigInteger(hash).toString(16)` 格式化为
/// 带可选 `-` 前缀的小写有符号补码十六进制字符串（无多余前导零）。
std::string minecraftSignedHexDigest(std::span<const std::uint8_t, 20> hash);

/// 对齐 `Crypt.digestData(serverId, publicKey, secretKey)`：
/// 按 `serverId` + `sharedSecret` + `publicKeyDer` 顺序计算 SHA-1 并转为 Minecraft 十六进制摘要。
std::string digestData(std::string_view serverId,
                       std::span<const std::uint8_t> sharedSecret,
                       std::span<const std::uint8_t> publicKeyDer);

struct RsaPublicKey {
  std::vector<std::uint8_t> modulusBe;
  std::vector<std::uint8_t> exponentBe;
  std::vector<std::uint8_t> spkiDer;
};

struct RsaKeyPair {
  RsaPublicKey publicKey;
  std::vector<std::uint8_t> pBe;
  std::vector<std::uint8_t> qBe;
  std::vector<std::uint8_t> dBe;
  std::vector<std::uint8_t> dpBe;
  std::vector<std::uint8_t> dqBe;
  std::vector<std::uint8_t> qInvBe;
};

/// 将大端无符号 (modulus, exponent) 编码为 X.509 SubjectPublicKeyInfo DER。
std::vector<std::uint8_t>
encodeRsaPublicKeySpkiDer(std::span<const std::uint8_t> modulusBe,
                          std::span<const std::uint8_t> exponentBe);

/// 解析 X.509 SubjectPublicKeyInfo DER 为 RSA 公钥；格式非法时返回 std::nullopt。
std::optional<RsaPublicKey>
parseRsaPublicKeySpkiDer(std::span<const std::uint8_t> spkiDer);

/// 使用随机素数生成 1024-bit RSA 密钥对（e = 65537）。
RsaKeyPair generateRsa1024KeyPair();

/// 返回一组预先计算好的确定性 1024-bit RSA 测试密钥对，用于快速可复现单元测试。
const RsaKeyPair &deterministicTestRsa1024KeyPair();

/// RSAES-PKCS1-V1_5-ENCRYPT（使用给定公钥加密明文）。
std::vector<std::uint8_t>
rsaEncryptPkcs1v15(const RsaPublicKey &publicKey,
                   std::span<const std::uint8_t> plaintext);

/// RSAES-PKCS1-V1_5-DECRYPT（使用私钥 CRT 解密密文）；密文长度或填充非法返回 std::nullopt。
std::optional<std::vector<std::uint8_t>>
rsaDecryptPkcs1v15(const RsaKeyPair &keyPair,
                   std::span<const std::uint8_t> ciphertext);

/// 在线正版验证返回的玩家档案属性（如 textures 皮肤数据与签名）。
struct AuthProfileProperty {
  std::string name;
  std::string value;
  std::optional<std::string> signature;
};

/// 在线正版验证返回的角色档案（16 字节 UUID、规范化用户名及属性列表）。
struct AuthProfile {
  std::array<std::uint8_t, 16> uuid{};
  std::string name;
  std::vector<AuthProfileProperty> properties;
};

/// 可注入的会话校验回调：传入玩家名与 Minecraft 有符号服务器摘要，返回验证档案或 std::nullopt。
using AuthVerifierFn = std::function<std::optional<AuthProfile>(
    std::string_view username, std::string_view serverHash)>;

/// 解析 Mojang sessionserver `hasJoined` JSON 响应体；格式错误或字段缺失时返回 std::nullopt。
std::optional<AuthProfile> parseMojangHasJoinedJson(std::string_view jsonText);

/// 默认 Mojang `https://sessionserver.mojang.com/session/minecraft/hasJoined` 查询实现。
std::optional<AuthProfile>
defaultMojangHasJoinedVerifier(std::string_view username,
                               std::string_view serverHash);

/// 异步在线正版验证请求句柄：由后台工作线程完成 HTTP 请求并通过 future 交付结果，
/// 析构不会阻塞服务端主线程。
struct AsyncAuthRequest {
  std::shared_future<std::optional<AuthProfile>> future;
  std::shared_ptr<std::atomic<bool>> cancelled;
};

/// 启动非阻塞异步 Mojang 正版验证；若 `verifier` 为空则使用默认 Mojang HTTP 查询。
AsyncAuthRequest startAsyncAuthVerification(AuthVerifierFn verifier,
                                            std::string username,
                                            std::string serverHash);

} // namespace tuff::net::crypto
