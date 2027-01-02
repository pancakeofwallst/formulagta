#include "race_ai/core/course_table.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace race_ai::core {
namespace {

// How the game's scripts are coded: an opcode is its 16 bits times a factor, an
// operand byte is first mixed with a key for its place and then multiplied.
constexpr std::uint16_t kOpcodeFactor = 0x3315u;
constexpr std::uint8_t kOperandFactor = 0x6Du;
constexpr std::uint8_t kOperandKeys[4] = {0x85u, 0x94u, 0xA7u, 0xB6u};
constexpr int kMostSteps = 4096;

// The number that undoes an odd factor, modulo the size of T.
template <typename T>
constexpr T Inverse(T factor) {
  std::uint32_t inverse = factor;
  for (int i = 0; i < 5; ++i) inverse *= 2u - factor * inverse;
  return static_cast<T>(inverse);
}
static_assert(static_cast<std::uint16_t>(
                  Inverse(kOpcodeFactor) *
                  static_cast<std::uint32_t>(kOpcodeFactor)) == 1u);
static_assert(static_cast<std::uint8_t>(Inverse(kOperandFactor) *
                                        kOperandFactor) == 1u);

std::uint8_t OperandByte(const std::uint8_t* instruction, std::size_t index) {
  return static_cast<std::uint8_t>(
      (instruction[2 + index] ^ kOperandKeys[index]) * kOperandFactor);
}

std::int32_t OperandInt(const std::uint8_t* instruction) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(OperandByte(instruction, i)) << (8 * i);
  }
  return static_cast<std::int32_t>(value);
}

void PutOperandByte(std::vector<std::uint8_t>* code, std::size_t index,
                    std::uint8_t plain) {
  code->push_back(static_cast<std::uint8_t>(
      static_cast<std::uint8_t>(plain * Inverse(kOperandFactor)) ^
      kOperandKeys[index]));
}

// Its length with the operand, or 0 when such a function has no business with it.
std::size_t LengthOf(std::uint16_t code) {
  if (code >= opcode::kPushZero && code <= opcode::kPushNine) return 2;
  switch (code) {
    case opcode::kLoadArgument:
    case opcode::kLoadLocal:
    case opcode::kReturnValue:
      return 2;
    case opcode::kStoreLocalKeep:
    case opcode::kPushByte:
    case opcode::kPushPower:
    case opcode::kEnter:
      return 3;
    case opcode::kPushInt:
    case opcode::kJump:
    case opcode::kJumpEqual:
    case opcode::kJumpNotEqual:
    case opcode::kJumpGreater:
      return 6;
    default:
      return 0;
  }
}

// The instruction at `at`, or a length of 0 when there is none we know.
std::size_t Decode(const std::vector<std::uint8_t>& code, std::size_t at,
                   std::uint16_t* op) {
  if (at >= code.size() || code.size() - at < 2) return 0;
  const std::uint32_t raw = static_cast<std::uint32_t>(code[at]) |
                            static_cast<std::uint32_t>(code[at + 1]) << 8;
  *op = static_cast<std::uint16_t>(raw * kOpcodeFactor);
  const std::size_t length = LengthOf(*op);
  return length <= code.size() - at ? length : 0;
}

// What a pushing instruction pushes, unless it is the argument or the local.
bool Constant(const std::uint8_t* instruction, std::uint16_t op,
              std::int32_t* value) {
  if (op >= opcode::kPushZero && op <= opcode::kPushNine) {
    *value = op - opcode::kPushZero;
  } else if (op == opcode::kPushByte) {
    *value = OperandByte(instruction, 0);
  } else if (op == opcode::kPushPower) {
    *value = static_cast<std::int32_t>(1u << (OperandByte(instruction, 0) & 31u));
  } else if (op == opcode::kPushInt) {
    *value = OperandInt(instruction);
  } else {
    return false;
  }
  return true;
}

// The function only ever compares the course with constants, so between two
// neighbouring ones it gives one answer. Asking on each constant, right beside it
// and at both ends therefore asks for every number there is.
std::vector<std::int32_t> BesideAll(const std::vector<std::int32_t>& constants) {
  constexpr std::int32_t kLowest = std::numeric_limits<std::int32_t>::min();
  constexpr std::int32_t kHighest = std::numeric_limits<std::int32_t>::max();
  std::vector<std::int32_t> places{kLowest, kHighest};
  for (const std::int32_t constant : constants) {
    if (constant > kLowest) places.push_back(constant - 1);
    if (constant < kHighest) places.push_back(constant + 1);
  }
  places.erase(std::remove_if(places.begin(), places.end(),
                              [&](std::int32_t place) {
                                return std::find(constants.begin(),
                                                 constants.end(),
                                                 place) != constants.end();
                              }),
               places.end());
  return places;
}

bool Fail(std::string* why, const char* reason) {
  if (why != nullptr) *why = reason;
  return false;
}

}  // namespace

const CourseValue* CourseTable::Find(std::int32_t course) const {
  for (const CourseValue& row : rows) {
    if (row.course == course) return &row;
  }
  return nullptr;
}

std::uint64_t Fnv1aBytes(const std::uint8_t* bytes, std::size_t size) {
  std::uint64_t hash = 0xCBF29CE484222325ull;
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= bytes[i];
    hash *= 0x100000001B3ull;
  }
  return hash;
}

bool IsKnownFunction(const KnownFunction& known,
                     const std::vector<std::uint8_t>& code) {
  return known.size != 0 && code.size() == known.size &&
         Fnv1aBytes(code.data(), code.size()) == known.fnv1a;
}

void PutInstruction(std::vector<std::uint8_t>* code, std::uint16_t op) {
  const std::uint32_t raw =
      static_cast<std::uint32_t>(op) * Inverse(kOpcodeFactor);
  code->push_back(static_cast<std::uint8_t>(raw));
  code->push_back(static_cast<std::uint8_t>(raw >> 8));
}

void PutInstruction8(std::vector<std::uint8_t>* code, std::uint16_t op,
                     std::uint8_t operand) {
  PutInstruction(code, op);
  PutOperandByte(code, 0, operand);
}

void PutInstruction32(std::vector<std::uint8_t>* code, std::uint16_t op,
                      std::int32_t operand) {
  PutInstruction(code, op);
  const auto bits = static_cast<std::uint32_t>(operand);
  for (std::size_t i = 0; i < 4; ++i) {
    PutOperandByte(code, i, static_cast<std::uint8_t>(bits >> (8 * i)));
  }
}

bool RunCourseFunction(const std::vector<std::uint8_t>& code,
                       std::int32_t course, std::int32_t* value) {
  std::int32_t stack[4] = {};
  std::size_t depth = 0;
  std::int32_t local = 0;
  bool local_set = false;
  std::size_t at = 0;
  for (int step = 0; step < kMostSteps; ++step) {
    std::uint16_t op = 0;
    const std::size_t length = Decode(code, at, &op);
    // Only the first instruction sets the function up.
    if (length == 0 || (op == opcode::kEnter) != (at == 0)) return false;
    const std::uint8_t* const instruction = code.data() + at;
    at += length;
    if (op == opcode::kEnter) continue;

    std::int32_t pushed = 0;
    bool pushes = Constant(instruction, op, &pushed);
    if (op == opcode::kLoadArgument) {
      pushed = course;
      pushes = true;
    } else if (op == opcode::kLoadLocal) {
      if (!local_set) return false;
      pushed = local;
      pushes = true;
    }
    if (pushes) {
      if (depth == std::size(stack)) return false;
      stack[depth++] = pushed;
      continue;
    }
    if (op == opcode::kStoreLocalKeep) {
      if (depth == 0) return false;
      local = stack[depth - 1];
      local_set = true;
      continue;
    }
    if (op == opcode::kReturnValue) {
      if (depth != 1) return false;
      *value = stack[0];
      return true;
    }
    bool jumps = op == opcode::kJump;
    if (!jumps) {
      if (depth < 2) return false;
      const std::int32_t right = stack[--depth];
      const std::int32_t left = stack[--depth];
      jumps = op == opcode::kJumpEqual      ? left == right
              : op == opcode::kJumpNotEqual ? left != right
                                            : left > right;
    }
    if (jumps) {
      const std::int64_t target =
          static_cast<std::int64_t>(instruction - code.data()) + 2 +
          OperandInt(instruction);
      if (target <= 0 || target >= static_cast<std::int64_t>(code.size())) {
        return false;
      }
      at = static_cast<std::size_t>(target);
    }
  }
  return false;
}

bool ReadCourseTable(const KnownFunction& known,
                     const std::vector<std::uint8_t>& code, CourseTable* table,
                     std::string* why) {
  if (!IsKnownFunction(known, code)) {
    return Fail(why, "not the function of game build 1.0.2.1");
  }
  CourseTable result;
  std::vector<std::int32_t> constants;
  for (std::size_t at = 0; at < code.size();) {
    std::uint16_t op = 0;
    const std::size_t length = Decode(code, at, &op);
    if (length == 0) return Fail(why, "an instruction is not known");
    std::int32_t constant = 0;
    if (Constant(code.data() + at, op, &constant) &&
        std::find(constants.begin(), constants.end(), constant) ==
            constants.end()) {
      constants.push_back(constant);
      // The answers are pushed by shorter instructions. Should one be pushed like
      // a course, it only adds a row that says what all others get.
      if (op == opcode::kPushInt) result.rows.push_back({constant, 0});
    }
    at += length;
  }
  for (CourseValue& row : result.rows) {
    if (!RunCourseFunction(code, row.course, &row.value)) {
      return Fail(why, "the function does something unknown");
    }
  }
  const std::vector<std::int32_t> beside = BesideAll(constants);
  if (!RunCourseFunction(code, beside.front(), &result.otherwise)) {
    return Fail(why, "the function does something unknown");
  }
  const auto like_all_others = [&](std::int32_t course) {
    std::int32_t value = 0;
    return RunCourseFunction(code, course, &value) && value == result.otherwise;
  };
  for (const std::int32_t place : beside) {
    if (!like_all_others(place)) return Fail(why, "the function is no plain table");
  }
  for (const std::int32_t constant : constants) {
    if (result.Find(constant) == nullptr && !like_all_others(constant)) {
      return Fail(why, "the function is no plain table");
    }
  }
  if (result.rows.empty()) return Fail(why, "the function names no course");
  *table = std::move(result);
  return true;
}

bool ChangeCourseTable(const KnownFunction& known,
                       const std::vector<std::uint8_t>& original,
                       const std::vector<CourseValue>& changes,
                       std::vector<std::uint8_t>* changed, std::string* why) {
  CourseTable table;
  if (!ReadCourseTable(known, original, &table, why)) return false;
  if (changes.empty()) return Fail(why, "nothing to change");
  for (const CourseValue& change : changes) {
    const auto row = std::find_if(
        table.rows.begin(), table.rows.end(),
        [&](const CourseValue& known_row) {
          return known_row.course == change.course;
        });
    if (row == table.rows.end()) return Fail(why, "no such course");
    row->value = change.value;
  }

  // One question after the other instead of the game's search. This is the form
  // that has been raced; the function runs a few times per race.
  std::vector<std::uint8_t> code(original.begin(), original.begin() + 3);
  for (const CourseValue& row : table.rows) {
    if (row.value == table.otherwise) continue;
    PutInstruction(&code, opcode::kLoadArgument);
    PutInstruction32(&code, opcode::kPushInt, row.course);
    // Over its own number, the next push and the return.
    PutInstruction32(&code, opcode::kJumpNotEqual, 4 + 6 + 2);
    PutInstruction32(&code, opcode::kPushInt, row.value);
    PutInstruction(&code, opcode::kReturnValue);
  }
  PutInstruction32(&code, opcode::kPushInt, table.otherwise);
  PutInstruction(&code, opcode::kReturnValue);
  if (code.size() > original.size()) return Fail(why, "no room for the changes");
  // Nothing leads to what is left behind it.
  code.insert(code.end(),
              original.begin() + static_cast<std::ptrdiff_t>(code.size()),
              original.end());

  std::vector<std::int32_t> courses;
  for (const CourseValue& row : table.rows) {
    std::int32_t value = 0;
    if (!RunCourseFunction(code, row.course, &value) || value != row.value) {
      return Fail(why, "the changed function gives a wrong answer");
    }
    courses.push_back(row.course);
  }
  for (const std::int32_t place : BesideAll(courses)) {
    std::int32_t value = 0;
    if (!RunCourseFunction(code, place, &value) || value != table.otherwise) {
      return Fail(why, "the changed function gives a wrong answer");
    }
  }
  *changed = std::move(code);
  return true;
}

}  // namespace race_ai::core
