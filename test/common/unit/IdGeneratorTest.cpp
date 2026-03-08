/**
 * @file IdGeneratorTest.cpp
 * @brief IdGenerator 单元测试
 * 
 * 测试 ID 生成函数，确保生成的 ID 符合规范要求。
 */

#include <gtest/gtest.h>
#include "id/IdGenerator.h"
#include <cctype>
#include <unordered_set>

namespace dcp {

// ==================== GenerateRandomAlphaNumericId 测试 ====================

TEST(IdGeneratorTest, GenerateRandomAlphaNumericId_Length) {
    // 测试生成指定长度的 ID
    std::string id16 = GenerateRandomAlphaNumericId(16);
    EXPECT_EQ(id16.length(), 16);
    
    std::string id32 = GenerateRandomAlphaNumericId(32);
    EXPECT_EQ(id32.length(), 32);
    
    std::string id8 = GenerateRandomAlphaNumericId(8);
    EXPECT_EQ(id8.length(), 8);
}

TEST(IdGeneratorTest, GenerateRandomAlphaNumericId_ZeroLength) {
    // 测试长度为 0 的情况
    std::string id = GenerateRandomAlphaNumericId(0);
    EXPECT_TRUE(id.empty());
}

TEST(IdGeneratorTest, GenerateRandomAlphaNumericId_OnlyAlphaNumeric) {
    // 测试生成的 ID 只包含字母和数字
    std::string id = GenerateRandomAlphaNumericId(100);
    
    for (char c : id) {
        EXPECT_TRUE(std::isalnum(static_cast<unsigned char>(c))) 
            << "Character '" << c << "' is not alphanumeric";
    }
}

TEST(IdGeneratorTest, GenerateRandomAlphaNumericId_Uniqueness) {
    // 测试生成的 ID 唯一性（批量测试）
    std::unordered_set<std::string> ids;
    const int count = 1000;
    const size_t length = 16;
    
    for (int i = 0; i < count; ++i) {
        std::string id = GenerateRandomAlphaNumericId(length);
        ids.insert(id);
    }
    
    // 生成 1000 个 ID，应该都是唯一的
    // 理论上有极小概率碰撞，但 16 位字母数字有 62^16 种组合，碰撞概率极低
    EXPECT_EQ(ids.size(), count) 
        << "Generated IDs are not unique enough";
}

TEST(IdGeneratorTest, GenerateRandomAlphaNumericId_NoSpecialCharacters) {
    // 测试不包含特殊字符
    std::string id = GenerateRandomAlphaNumericId(50);
    
    for (char c : id) {
        EXPECT_FALSE(c == '-' || c == '_' || c == ' ' || c == '.' || c == '/') 
            << "ID contains special character: " << c;
    }
}

TEST(IdGeneratorTest, GenerateRandomAlphaNumericId_LargeLength) {
    // 测试生成较长的 ID
    std::string id = GenerateRandomAlphaNumericId(256);
    EXPECT_EQ(id.length(), 256);
    
    // 确保所有字符都是字母数字
    for (char c : id) {
        EXPECT_TRUE(std::isalnum(static_cast<unsigned char>(c)));
    }
}

// ==================== GenerateRequestId 测试 ====================

TEST(IdGeneratorTest, GenerateRequestId_Format) {
    // 测试 requestId 格式：req-<source>-<time_hex>-<random8>
    std::string requestId = GenerateRequestId("test");
    
    // 应该以 "req-test-" 开头
    EXPECT_TRUE(requestId.find("req-test-") == 0) 
        << "RequestId format incorrect: " << requestId;
}

TEST(IdGeneratorTest, GenerateRequestId_EmptySource) {
    // 测试空源的情况
    std::string requestId = GenerateRequestId("");
    
    // 应该以 "req--" 开头
    EXPECT_TRUE(requestId.find("req--") == 0) 
        << "RequestId with empty source incorrect: " << requestId;
}

TEST(IdGeneratorTest, GenerateRequestId_Uniqueness) {
    // 测试生成的 requestId 唯一性
    std::unordered_set<std::string> requestIds;
    const int count = 500;
    
    for (int i = 0; i < count; ++i) {
        std::string requestId = GenerateRequestId("manager");
        requestIds.insert(requestId);
    }
    
    // 即使在同一毫秒内生成，由于有随机后缀，也应该是唯一的
    EXPECT_EQ(requestIds.size(), count) 
        << "Generated requestIds are not unique enough";
}

TEST(IdGeneratorTest, GenerateRequestId_DifferentSources) {
    // 测试不同源生成的 ID 应该包含对应的源名
    std::string req1 = GenerateRequestId("manager");
    std::string req2 = GenerateRequestId("worker");
    std::string req3 = GenerateRequestId("http");
    
    EXPECT_NE(req1.find("req-manager-"), std::string::npos);
    EXPECT_NE(req2.find("req-worker-"), std::string::npos);
    EXPECT_NE(req3.find("req-http-"), std::string::npos);
    
    // 三个 ID 应该不同
    EXPECT_NE(req1, req2);
    EXPECT_NE(req2, req3);
    EXPECT_NE(req1, req3);
}

TEST(IdGeneratorTest, GenerateRequestId_LongSource) {
    // 测试长源名称
    std::string longSource(100, 'X');
    std::string requestId = GenerateRequestId(longSource);
    
    EXPECT_NE(requestId.find("req-" + longSource + "-"), std::string::npos);
}

// ==================== 综合测试 ====================

TEST(IdGeneratorTest, MultipleGenerations_NoCollision) {
    // 综合测试：同时生成多种 ID，确保没有碰撞
    std::unordered_set<std::string> allIds;
    
    // 生成 jobId 类型的 ID
    for (int i = 0; i < 200; ++i) {
        std::string jobId = GenerateRandomAlphaNumericId(16);
        allIds.insert(jobId);
    }
    
    // 生成 taskId 类型的 ID
    for (int i = 0; i < 200; ++i) {
        std::string taskId = GenerateRandomAlphaNumericId(16);
        allIds.insert(taskId);
    }
    
    // 生成 requestId
    for (int i = 0; i < 200; ++i) {
        std::string requestId = GenerateRequestId("test");
        allIds.insert(requestId);
    }
    
    // 600 个 ID 应该都是唯一的
    EXPECT_EQ(allIds.size(), 600);
}

TEST(IdGeneratorTest, ConsistentCharacterSet) {
    // 测试字符集一致性：多次生成的 ID 应该使用相同的字符集
    const int samples = 10;
    std::unordered_set<char> charSet;
    
    for (int i = 0; i < samples; ++i) {
        std::string id = GenerateRandomAlphaNumericId(50);
        for (char c : id) {
            charSet.insert(c);
        }
    }
    
    // 字符集应该只包含 [0-9a-zA-Z]
    for (char c : charSet) {
        EXPECT_TRUE((c >= '0' && c <= '9') || 
                    (c >= 'a' && c <= 'z') || 
                    (c >= 'A' && c <= 'Z')) 
            << "Unexpected character in charset: " << c;
    }
}

}  // namespace dcp
