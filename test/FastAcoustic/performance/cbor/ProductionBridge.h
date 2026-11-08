#ifndef DCP_CBOR_BENCHMARK_PRODUCTION_BRIDGE_H
#define DCP_CBOR_BENCHMARK_PRODUCTION_BRIDGE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class bhc_interface;
namespace cbor_probe {
// 仅供隔离性能测试：跨旧raw与新输出TU传递标准类型，不共享旧Options/协议类型。
struct EventBlock
{
    std::array<std::string_view, 40> columns;
    std::size_t count = 0;
};
struct EventView
{
    std::vector<EventBlock> blocks;
    std::vector<std::string_view> ends;
    std::size_t count = 0;
};
struct Numeric
{
    std::uint64_t tag = 86;
    std::string_view bytes;
};
struct Block
{
    std::vector<Numeric> columns;
    std::size_t count = 0;
};
struct View
{
    std::vector<Numeric> arrays;
    std::vector<Block> blocks, descriptors;
    std::vector<std::string_view> ends;
    std::vector<std::uint32_t> meta;
};
std::string EncodeProductionEvent(const bhc_interface&, std::size_t, const std::function<void()>&);
std::string
EncodeProductionOther(const bhc_interface&, const std::vector<double>&, const std::string&, std::size_t, const std::function<void()>&);
EventView DecodeProductionEvent(std::string_view);
View DecodeProductionOther(std::string_view, const std::string&);
}  // namespace cbor_probe
#endif
