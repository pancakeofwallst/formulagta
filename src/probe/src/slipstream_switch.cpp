#include "slipstream_switch.hpp"

#include <windows.h>

namespace race_ai::probe {
namespace {

bool ReadByte(std::uint64_t address, std::uint8_t* value) noexcept {
  if (address < 0x10000ull || address >= 0x00007fffffff0000ull) return false;
  __try {
    *value = *reinterpret_cast<const volatile std::uint8_t*>(address);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

bool WriteByte(std::uint64_t address, std::uint8_t value) noexcept {
  __try {
    *reinterpret_cast<volatile std::uint8_t*>(address) = value;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

}  // namespace

bool StockSlipstream::Hold(std::uint64_t address,
                           core::SlipstreamWish wish) noexcept {
  address_ = address;
  const int asked = asked_.exchange(-1, std::memory_order_relaxed);
  if (asked >= 0) keeper_.ScriptAsked(asked != 0);
  if (wish == core::SlipstreamWish::kLeaveAlone && !keeper_.holding()) {
    now_ = -1;
    return true;
  }
  std::uint8_t value = 0;
  if (!ReadByte(address, &value)) {
    now_ = -1;
    return false;
  }
  const core::SlipstreamKeeper::Step step = keeper_.Next(wish, value);
  if (step.write &&
      (!WriteByte(address, step.value) || !ReadByte(address, &value))) {
    now_ = -1;
    return false;
  }
  now_ = value;
  return wish == core::SlipstreamWish::kLeaveAlone ||
         (value != 0) == (wish == core::SlipstreamWish::kHoldOn);
}

bool SlipstreamTestFile::Open(const std::wstring& path, const char* version) {
  Close();
  file_ = _wfopen(path.c_str(), L"wb");
  if (file_ == nullptr) return false;
  std::fprintf(
      file_,
      "# formula-gta slipstream test 1 version=%s\n"
      "t,block,on,byte,who,vehicle,model,x,y,hx,hy,speed,speed_t,throttle,"
      "brake,corner,level,wake,other,timer,flags\n",
      version);
  return std::fflush(file_) == 0;
}

void SlipstreamTestFile::Block(const core::SlipstreamBlocks::Block& block,
                               const char* settings) {
  if (file_ == nullptr) return;
  std::fprintf(file_, "# block %u on=%d from=%.3f to=%.3f %s\n", block.number,
               block.on ? 1 : 0, block.from_sec, block.to_sec, settings);
  // So no more than one block is lost when the game crashes.
  std::fflush(file_);
}

void SlipstreamTestFile::Row(const core::SlipstreamBlocks::Block& block,
                             int byte, const SlipstreamSample& car) {
  if (file_ == nullptr) return;
  std::fprintf(
      file_,
      "%.3f,%u,%d,%d,%c,%llX,%08X,%.3f,%.3f,%.4f,%.4f,%.3f,%.3f,%.3f,%.3f,%d,%d,",
      car.at_sec, block.number, block.on ? 1 : 0, byte, car.player ? 'p' : 'o',
      static_cast<unsigned long long>(car.vehicle), car.model, car.x, car.y,
      car.heading_x, car.heading_y, car.speed_mps, car.speed_at_sec,
      car.throttle, car.brake, car.corner ? 1 : 0, car.physics_level);
  if (car.wake_known) {
    std::fprintf(file_, "%.5g,%.5g,%.5g,%08X\n", static_cast<double>(car.wake),
                 static_cast<double>(car.other), static_cast<double>(car.timer),
                 car.flags);
  } else {
    std::fputs(",,,\n", file_);
  }
}

void SlipstreamTestFile::Close() noexcept {
  if (file_ != nullptr) std::fclose(file_);
  file_ = nullptr;
}

}  // namespace race_ai::probe
