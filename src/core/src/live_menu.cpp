#include "race_ai/core/live_menu.hpp"

#include "race_ai/core/json.hpp"

#include <cmath>
#include <cstdio>

namespace race_ai::core {
namespace {

LiveMenuParseResult Invalid(std::string message) {
  LiveMenuParseResult result;
  result.status = LiveMenuParseStatus::kInvalid;
  result.error = std::move(message);
  return result;
}

bool UnitNumber(const JsonValue& value, double* out) {
  if (!value.IsNumber()) return false;
  const double number = value.AsNumber();
  if (!std::isfinite(number) || number < 0.0 || number > 1.0) return false;
  *out = number;
  return true;
}

}  // namespace

bool FunModeCounts(const LiveMenuConfig& config) {
  return config.enabled && config.fun_mode && !config.extra_speed;
}

LiveMenuParseResult ParseLiveMenuStorage(std::string_view text,
                                         std::string_view key) {
  const JsonParseResult parsed = ParseJson(text);
  if (!parsed.ok) {
    return Invalid("JSON parse failed: " + parsed.error);
  }
  if (!parsed.value.IsObject()) {
    return Invalid("storage root must be an object");
  }
  const JsonValue* entry = parsed.value.Find(key);
  if (entry == nullptr) {
    LiveMenuParseResult result;
    result.status = LiveMenuParseStatus::kMissing;
    return result;
  }
  if (!entry->IsObject()) {
    return Invalid("live menu entry must be an object");
  }

  LiveMenuParseResult result;
  const JsonValue* enabled = entry->Find("enabled");
  const JsonValue* skill = entry->Find("skill");
  const JsonValue* aggression = entry->Find("aggression");
  const JsonValue* catchup = entry->Find("nativeCatchUpDisabled");
  if (enabled == nullptr || !enabled->IsBool()) {
    return Invalid("enabled must be a boolean");
  }
  if (skill == nullptr || !UnitNumber(*skill, &result.config.skill)) {
    return Invalid("skill must be a finite number from 0 to 1");
  }
  if (aggression == nullptr ||
      !UnitNumber(*aggression, &result.config.aggression)) {
    return Invalid("aggression must be a finite number from 0 to 1");
  }
  if (catchup == nullptr || !catchup->IsBool()) {
    return Invalid("nativeCatchUpDisabled must be a boolean");
  }
  if (const JsonValue* extra = entry->Find("verstappen"); extra != nullptr) {
    if (!extra->IsBool()) return Invalid("verstappen must be a boolean");
    result.config.extra_speed = extra->AsBool();
  }
  if (const JsonValue* fun = entry->Find("funMode"); fun != nullptr) {
    if (!fun->IsBool()) return Invalid("funMode must be a boolean");
    result.config.fun_mode = fun->AsBool();
  }
  result.status = LiveMenuParseStatus::kOk;
  result.config.enabled = enabled->AsBool();
  result.config.native_catchup_disabled = catchup->AsBool();
  return result;
}

std::string SerializeLiveMenuStorage(const LiveMenuConfig& config) {
  char text[256]{};
  std::snprintf(
      text, sizeof(text),
      "{\"live_controls\":{\"enabled\":%s,\"skill\":%.2f,"
      "\"verstappen\":%s,\"funMode\":%s,"
      "\"aggression\":%.2f,\"nativeCatchUpDisabled\":%s}}\n",
      config.enabled ? "true" : "false", config.skill,
      config.extra_speed ? "true" : "false",
      config.fun_mode ? "true" : "false", config.aggression,
      config.native_catchup_disabled ? "true" : "false");
  return text;
}

void ApplyLiveMenuConfig(const LiveMenuConfig& overlay,
                         DriverPolicyConfig* policy,
                         bool* native_catchup_disabled) {
  if (policy != nullptr) {
    policy->enabled = overlay.enabled;
    policy->skill = overlay.extra_speed ? 1.0 : overlay.skill;
    policy->extra_speed = overlay.extra_speed;
    policy->fun_mode = overlay.fun_mode;
    policy->aggression = overlay.aggression;
  }
  if (native_catchup_disabled != nullptr) {
    *native_catchup_disabled = overlay.native_catchup_disabled;
  }
}

}  // namespace race_ai::core
