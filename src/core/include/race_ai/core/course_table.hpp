#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The game keeps the laps of each race course in one small function of its shared
// script, and the number of cars in another: a course's number goes in, a number
// comes out. This reads such a function's bytecode and writes one that answers
// differently for some courses. It only works on copies and never touches the game.
namespace race_ai::core {

// A function as it is in game build 1.0.2.1. Anything else is refused.
struct KnownFunction {
  std::size_t code_offset = 0;
  std::size_t size = 0;
  std::uint64_t fnv1a = 0;
};
inline constexpr std::uint32_t kSharedScript = 0x08D17348u;
// Changed like this, races of 5 and 20 laps were run to their end (2026-12-28).
inline constexpr KnownFunction kLapFunction{0x26D9Du, 0x510u,
                                            0x063D6B1D969A7850ull};
// The player's car counts as well. Read from the game's script file, with the same
// reading giving the known hash above; no race was run with it changed.
inline constexpr KnownFunction kCarFunction{0x26877u, 0x526u,
                                            0x70D89205F178FB25ull};

struct CourseValue {
  std::int32_t course = 0;
  std::int32_t value = 0;
};
struct CourseTable {
  // Every number the function compares the course with.
  std::vector<CourseValue> rows;
  // What all others get.
  std::int32_t otherwise = 0;

  [[nodiscard]] const CourseValue* Find(std::int32_t course) const;
};

[[nodiscard]] std::uint64_t Fnv1aBytes(const std::uint8_t* bytes,
                                       std::size_t size);
[[nodiscard]] bool IsKnownFunction(const KnownFunction& known,
                                   const std::vector<std::uint8_t>& code);

// Runs the function for one course. False when it does anything unknown.
[[nodiscard]] bool RunCourseFunction(const std::vector<std::uint8_t>& code,
                                     std::int32_t course, std::int32_t* value);

// What the function answers for every possible number. False, with the reason in
// `why`, when it is not the known one or not a plain table.
[[nodiscard]] bool ReadCourseTable(const KnownFunction& known,
                                   const std::vector<std::uint8_t>& code,
                                   CourseTable* table, std::string* why);

// The same function, as long as before, with the courses in `changes` answering
// that instead. Checked for every possible course number before it is handed out;
// `changed` is only written on success.
[[nodiscard]] bool ChangeCourseTable(const KnownFunction& known,
                                     const std::vector<std::uint8_t>& original,
                                     const std::vector<CourseValue>& changes,
                                     std::vector<std::uint8_t>* changed,
                                     std::string* why);

// For writing and testing bytecode: an instruction with no operand, with one byte
// and with a 32-bit number.
void PutInstruction(std::vector<std::uint8_t>* code, std::uint16_t opcode);
void PutInstruction8(std::vector<std::uint8_t>* code, std::uint16_t opcode,
                     std::uint8_t operand);
void PutInstruction32(std::vector<std::uint8_t>* code, std::uint16_t opcode,
                      std::int32_t operand);

// The instructions such a function is made of. A jump counts from behind its
// opcode, that is from 2 bytes into the instruction.
namespace opcode {
inline constexpr std::uint16_t kLoadArgument = 2;
inline constexpr std::uint16_t kLoadLocal = 13;
inline constexpr std::uint16_t kStoreLocalKeep = 32;  // The value stays.
inline constexpr std::uint16_t kPushZero = 33;        // To 42, which pushes 9.
inline constexpr std::uint16_t kPushNine = 42;
inline constexpr std::uint16_t kPushByte = 45;
inline constexpr std::uint16_t kPushInt = 46;
inline constexpr std::uint16_t kPushPower = 51;  // 1 << its byte.
inline constexpr std::uint16_t kEnter = 131;
inline constexpr std::uint16_t kReturnValue = 145;
inline constexpr std::uint16_t kJump = 156;
inline constexpr std::uint16_t kJumpEqual = 165;
inline constexpr std::uint16_t kJumpNotEqual = 169;
inline constexpr std::uint16_t kJumpGreater = 173;
}  // namespace opcode

}  // namespace race_ai::core
