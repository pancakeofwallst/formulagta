#include "race_ai/core/config.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace race_ai::core {
namespace {

enum class SchemaKind { Object, Number, Boolean, String, Array, Weights };

struct Schema;
using SchemaPtr = std::shared_ptr<Schema>;

struct Schema {
  SchemaKind kind = SchemaKind::Number;
  double minimum = -std::numeric_limits<double>::infinity();
  double maximum = std::numeric_limits<double>::infinity();
  bool integer = false;
  std::vector<std::string> allowed;
  SchemaPtr item;
  std::vector<std::pair<std::string, SchemaPtr>> children;
};

SchemaPtr MakeNumber(double minimum = -std::numeric_limits<double>::infinity(),
                     double maximum = std::numeric_limits<double>::infinity(),
                     bool integer = false) {
  auto schema = std::make_shared<Schema>();
  schema->kind = SchemaKind::Number;
  schema->minimum = minimum;
  schema->maximum = maximum;
  schema->integer = integer;
  return schema;
}

SchemaPtr MakeBoolean() {
  auto schema = std::make_shared<Schema>();
  schema->kind = SchemaKind::Boolean;
  return schema;
}

SchemaPtr MakeString(std::vector<std::string> allowed = {}) {
  auto schema = std::make_shared<Schema>();
  schema->kind = SchemaKind::String;
  schema->allowed = std::move(allowed);
  return schema;
}

SchemaPtr MakeArray(SchemaPtr item) {
  auto schema = std::make_shared<Schema>();
  schema->kind = SchemaKind::Array;
  schema->item = std::move(item);
  return schema;
}

SchemaPtr MakeWeights(std::vector<std::string> allowed) {
  auto schema = std::make_shared<Schema>();
  schema->kind = SchemaKind::Weights;
  schema->allowed = std::move(allowed);
  return schema;
}

SchemaPtr MakeObject(
    std::vector<std::pair<std::string, SchemaPtr>> children) {
  auto schema = std::make_shared<Schema>();
  schema->kind = SchemaKind::Object;
  schema->children = std::move(children);
  return schema;
}

SchemaPtr BuildPresetSchema() {
  const SchemaPtr unit = MakeNumber(0.0, 1.0);
  const SchemaPtr nonnegative = MakeNumber(0.0);
  return MakeObject({
      {"pace", MakeNumber(0.8, 1.0)},
      {"lineQuality", unit},
      {"lineNoiseM", MakeNumber(0.0, 1.5)},
      {"brakeBiasM", MakeNumber(-5.0, 20.0)},
      {"brakeJitterM", MakeNumber(0.0, 10.0)},
      {"reactionTime", MakeNumber(0.12, 0.6)},
      {"throttleExit", unit},
      {"mistakeRate", MakeNumber(0.0, 0.25)},
      {"mistakeSeverity", unit},
      {"mistakeWeights",
       MakeWeights({"early_brake", "late_brake", "run_wide", "early_turn_in",
                    "wheelspin", "lockup", "hesitation"})},
      {"consistency", MakeNumber(0.0, 0.04)},
      {"recoverySkill", unit},
      {"aggression", unit},
      {"defend", unit},
      {"pressureSensitivity", unit},
      {"boostPolicy", MakeString({"none", "random", "basic", "optimal"})},
  });
}

SchemaPtr BuildConfigSchema() {
  const SchemaPtr unit = MakeNumber(0.0, 1.0);
  const SchemaPtr nonnegative = MakeNumber(0.0);
  const SchemaPtr positive =
      MakeNumber(std::numeric_limits<double>::denorm_min());
  const SchemaPtr preset = BuildPresetSchema();
  return MakeObject({
      {"version", MakeNumber(1.0, 1.0, true)},
      {"activePreset",
       MakeString({"rookie", "amateur", "pro", "elite", "custom"})},
      {"driverSkill",
       MakeObject({
           {"enabled", MakeBoolean()},
           {"skill", unit},
           {"aggression", unit},
           {"cornerMinEntrySpeedMps", MakeNumber(0.0, 80.0)},
           {"anticipationSec", MakeNumber(0.0, 1.0)},
           {"mistakeRateMax", unit},
           {"mistakeSeverity", unit},
           {"mistakeFastShare", unit},
           {"mistakeFastGain", unit},
           {"mistakeSlowLoss", unit},
           {"aggressionRisk", unit},
       })},
      {"nativeCatchUp",
       MakeObject({{"disabled", MakeBoolean()}})},
      {"catchUp",
       MakeObject({
           {"mode", MakeString({"off", "fair", "arcade"})},
           {"strength", unit},
           {"deadbandSec", nonnegative},
           {"fullEffectSec", nonnegative},
           {"paceBoostMax", unit},
           {"paceCutMax", unit},
           {"arcadePowerMax", unit},
       })},
      {"field",
       MakeObject({
           {"spread", nonnegative},
           {"mixedField", MakeBoolean()},
           {"seed", MakeNumber(0.0, 4294967295.0, true)},
       })},
      {"respawn",
       MakeObject({
           {"flippedSec", nonnegative},
           {"stuckSec", nonnegative},
           {"offTrackSec", nonnegative},
           {"speedFactor", nonnegative},
           {"maxSpeed", nonnegative},
           {"clearAheadM", nonnegative},
           {"clearBehindM", nonnegative},
           {"clearSideM", nonnegative},
           {"stepBackM", positive},
           {"maxStepBackM", nonnegative},
           {"ghostSec", nonnegative},
           {"teleportDetectM", positive},
       })},
      {"line",
       MakeObject({
           {"sampleSpacingM", positive},
           {"edgeMarginM", nonnegative},
           {"defaultHalfWidthM", positive},
           {"levels", MakeArray(MakeNumber(1.0, 1000000.0, true))},
           {"itersPerLevel", MakeNumber(1.0, 1000000.0, true)},
       })},
      {"controller",
       MakeObject({
           {"lookaheadTimeSec", nonnegative},
           {"lookaheadBaseM", nonnegative},
           {"lookaheadMinM", nonnegative},
           {"lookaheadMaxM", nonnegative},
           {"speedPreviewSec", nonnegative},
           {"throttleBase", unit},
           {"throttleKp", nonnegative},
           {"brakeKp", nonnegative},
           {"brakeDeadbandMps", nonnegative},
           {"coastThrottle", unit},
           {"kYawDamp", nonnegative},
           {"yawDampingMax", unit},
           {"countersteerGain", nonnegative},
           {"countersteerMax", unit},
           {"stabilityThrottleCutMin", unit},
           {"stabilityThrottleCutMax", unit},
           {"slipLimitRad", nonnegative},
           {"yawErrorLimit", nonnegative},
           {"airborneThrottleMax", unit},
           {"dynamicCompensationEnabled", MakeBoolean()},
           {"lateralAccelFraction",
            MakeNumber(std::numeric_limits<double>::denorm_min(), 1.0)},
           {"tireCapacityFraction",
            MakeNumber(std::numeric_limits<double>::denorm_min(), 1.0)},
           {"steeringResponseSec", positive},
           {"maxYawAccelRadPerSec2", positive},
           {"minYawSpeedMps", positive},
           {"tractionGripFraction", positive},
           {"tractionThrottleMin", unit},
           {"tractionThrottleMax", unit},
           {"adaptiveYawRateGain", nonnegative},
           {"adaptiveYawSteerMax", unit},
       })},
      {"racecraft",
       MakeObject({
           {"lookAheadSec", nonnegative},
           {"overtakeRampM", positive},
           {"overtakeMinDeltaMs", nonnegative},
           {"followGapSecMin", nonnegative},
           {"followGapSecMax", nonnegative},
           {"lateralGapMinM", nonnegative},
           {"lateralGapMaxM", nonnegative},
           {"cautionSec", nonnegative},
       })},
      {"boost",
       MakeObject({
           {"reserve", unit},
           {"minZoneLengthM", nonnegative},
           {"kappaStraight", positive},
       })},
      {"presets",
       MakeObject({
           {"rookie", preset},
           {"amateur", preset},
           {"pro", preset},
           {"elite", preset},
           {"custom", preset},
       })},
      {"debug",
       MakeObject({
           {"overlay", MakeBoolean()},
           {"telemetry", MakeString({"laps", "trace", "all", "off"})},
           {"traceHz", positive},
           {"traceDriver", MakeNumber(-1.0, 2147483647.0, true)},
       })},
      {"hotkeys",
       MakeObject({
           {"cyclePreset", MakeString()},
           {"cycleCatchUp", MakeString()},
           {"toggleOverlay", MakeString()},
           {"reloadConfig", MakeString()},
       })},
  });
}

void Warn(std::vector<ConfigWarning>* warnings, std::string path,
          std::string message) {
  warnings->push_back(ConfigWarning{std::move(path), std::move(message)});
}

bool Contains(const std::vector<std::string>& values,
              const std::string& value) {
  return std::find(values.begin(), values.end(), value) != values.end();
}

JsonValue ValidateValue(const JsonValue& value, const Schema& schema,
                        const JsonValue* fallback, const std::string& path,
                        std::vector<ConfigWarning>* warnings) {
  if (schema.kind == SchemaKind::Object) {
    if (!value.IsObject()) {
      Warn(warnings, path, "expected object; using last good value");
      return fallback ? *fallback : JsonValue(JsonObject{});
    }
    JsonObject result;
    for (const auto& child : schema.children) {
      const std::string child_path = path.empty() ? child.first
                                                   : path + "." + child.first;
      const JsonValue* candidate = value.Find(child.first);
      const JsonValue* child_fallback =
          fallback && fallback->IsObject() ? fallback->Find(child.first) : nullptr;
      if (!candidate) {
        Warn(warnings, child_path, "missing value; using last good value");
        if (child_fallback) result.emplace_back(child.first, *child_fallback);
      } else {
        result.emplace_back(child.first,
                            ValidateValue(*candidate, *child.second,
                                          child_fallback, child_path,
                                          warnings));
      }
    }
    for (const auto& item : value.AsObject()) {
      bool known = false;
      for (const auto& child : schema.children) {
        if (child.first == item.first) known = true;
      }
      if (!known) {
        Warn(warnings, path.empty() ? item.first : path + "." + item.first,
             "unknown key ignored");
      }
    }
    return JsonValue(std::move(result));
  }

  if (schema.kind == SchemaKind::Weights) {
    if (!value.IsObject()) {
      Warn(warnings, path,
           "expected mistake-weight object; using last good value");
      return fallback ? *fallback : JsonValue(JsonObject{});
    }
    JsonObject result;
    const Schema unit{SchemaKind::Number, 0.0, 1.0, false};
    for (const std::string& type : schema.allowed) {
      const std::string child_path = path + "." + type;
      const JsonValue* candidate = value.Find(type);
      const JsonValue* child_fallback =
          fallback && fallback->IsObject() ? fallback->Find(type) : nullptr;
      if (!candidate) {
        if (child_fallback) {
          result.emplace_back(type, *child_fallback);
          Warn(warnings, child_path, "missing value; using last good value");
        }
      } else {
        result.emplace_back(type,
                            ValidateValue(*candidate, unit, child_fallback,
                                          child_path, warnings));
      }
    }
    for (const auto& item : value.AsObject()) {
      if (!Contains(schema.allowed, item.first)) {
        Warn(warnings, path + "." + item.first,
             "unknown mistake type ignored");
      }
    }
    double total = 0.0;
    for (const auto& item : result) total += item.second.AsNumber();
    if (total <= 0.0) {
      Warn(warnings, path,
           "mistake weights have zero total; using last good value");
      return fallback ? *fallback : JsonValue(std::move(result));
    }
    if (std::abs(total - 1.0) > 1e-6) {
      Warn(warnings, path,
           "mistake weights total " + std::to_string(total) + "; normalized");
      for (auto& item : result) item.second = JsonValue(item.second.AsNumber() / total);
    }
    return JsonValue(std::move(result));
  }

  if (schema.kind == SchemaKind::Array) {
    if (!value.IsArray()) {
      Warn(warnings, path, "expected array; using last good value");
      return fallback ? *fallback : JsonValue(JsonArray{});
    }
    JsonArray result;
    const JsonArray& array = value.AsArray();
    for (std::size_t index = 0; index < array.size(); ++index) {
      const JsonValue* child_fallback = nullptr;
      if (fallback && fallback->IsArray() && index < fallback->AsArray().size()) {
        child_fallback = &fallback->AsArray()[index];
      }
      result.push_back(ValidateValue(array[index], *schema.item, child_fallback,
                                     path + "[" + std::to_string(index) + "]",
                                     warnings));
    }
    return JsonValue(std::move(result));
  }

  if (schema.kind == SchemaKind::Number) {
    if (!value.IsNumber() || !std::isfinite(value.AsNumber())) {
      Warn(warnings, path, "expected finite number; using last good value");
      return fallback ? *fallback : JsonValue(0.0);
    }
    double result = value.AsNumber();
    if (schema.integer) {
      const double truncated = std::trunc(result);
      if (truncated != result) Warn(warnings, path, "expected integer; truncated");
      result = truncated;
    }
    if (result < schema.minimum) {
      Warn(warnings, path, "value below minimum; clamped");
      result = schema.minimum;
    } else if (result > schema.maximum) {
      Warn(warnings, path, "value above maximum; clamped");
      result = schema.maximum;
    }
    return JsonValue(result);
  }

  if (schema.kind == SchemaKind::Boolean) {
    if (!value.IsBool()) {
      Warn(warnings, path, "expected boolean; using last good value");
      return fallback ? *fallback : JsonValue(false);
    }
    return value;
  }

  if (schema.kind == SchemaKind::String) {
    if (!value.IsString() ||
        (!schema.allowed.empty() &&
         !Contains(schema.allowed, value.AsString()))) {
      Warn(warnings, path, "invalid value; using last good value");
      return fallback ? *fallback : JsonValue(std::string());
    }
    return value;
  }

  throw std::logic_error("unsupported configuration schema kind");
}

JsonValue* MutableChild(JsonValue* object, const std::string& key) {
  for (auto& item : std::get<JsonObject>(object->value)) {
    if (item.first == key) return &item.second;
  }
  return nullptr;
}

void ValidateRelations(JsonValue* config, std::vector<ConfigWarning>* warnings) {
  auto ensure_minimum = [&](const char* section, const char* key,
                            const char* minimum_key, const char* message) {
    JsonValue* object = MutableChild(config, section);
    JsonValue* value = MutableChild(object, key);
    const JsonValue* minimum = object->Find(minimum_key);
    if (value->AsNumber() < minimum->AsNumber()) {
      Warn(warnings, std::string(section) + "." + key, message);
      *value = JsonValue(minimum->AsNumber());
    }
  };
  ensure_minimum("catchUp", "fullEffectSec", "deadbandSec",
                 "must be at least deadbandSec; using deadbandSec");
  ensure_minimum("controller", "lookaheadMaxM", "lookaheadMinM",
                 "must be at least lookaheadMinM; using lookaheadMinM");
  ensure_minimum("controller", "stabilityThrottleCutMax",
                 "stabilityThrottleCutMin",
                 "must be at least stabilityThrottleCutMin; using stabilityThrottleCutMin");
  ensure_minimum("controller", "tractionThrottleMax", "tractionThrottleMin",
                 "must be at least tractionThrottleMin; using tractionThrottleMin");
  ensure_minimum("racecraft", "followGapSecMax", "followGapSecMin",
                 "must be at least followGapSecMin; using followGapSecMin");
  ensure_minimum("racecraft", "lateralGapMaxM", "lateralGapMinM",
                 "must be at least lateralGapMinM; using lateralGapMinM");
  ensure_minimum("respawn", "maxStepBackM", "stepBackM",
                 "must allow at least one step back; using stepBackM");
  if (config->Find("line")->Find("levels")->AsArray().empty()) {
    Warn(warnings, "line.levels",
         "must contain at least one level; using [1]");
    *MutableChild(MutableChild(config, "line"), "levels") =
        JsonValue(JsonArray{JsonValue(1.0)});
  }
}

const JsonValue& RequiredObject(const JsonValue& object,
                                const std::string& key) {
  const JsonValue* value = object.Find(key);
  if (!value || !value->IsObject()) {
    throw std::invalid_argument("validated config is missing object " + key);
  }
  return *value;
}

double RequiredNumber(const JsonValue& object, const std::string& key) {
  const JsonValue* value = object.Find(key);
  if (!value || !value->IsNumber()) {
    throw std::invalid_argument("validated config is missing number " + key);
  }
  return value->AsNumber();
}

bool RequiredBool(const JsonValue& object, const std::string& key) {
  const JsonValue* value = object.Find(key);
  if (!value || !value->IsBool()) {
    throw std::invalid_argument("validated config is missing boolean " + key);
  }
  return value->AsBool();
}

}  // namespace

ConfigValidationResult ValidateConfig(const JsonValue& candidate,
                                      const JsonValue& last_good) {
  ConfigValidationResult result;
  if (!candidate.IsObject()) {
    result.ok = false;
    result.config = last_good;
    result.warnings.push_back(ConfigWarning{
        "", "configuration root must be an object; keeping last good config"});
    return result;
  }
  const SchemaPtr schema = BuildConfigSchema();
  result.config = ValidateValue(candidate, *schema, &last_good, "",
                                &result.warnings);
  ValidateRelations(&result.config, &result.warnings);
  result.ok = true;
  return result;
}

ConfigValidationResult ParseAndValidateConfig(std::string_view text,
                                              const JsonValue& last_good) {
  const JsonParseResult parsed = ParseJson(text);
  if (!parsed.ok) {
    ConfigValidationResult result;
    result.ok = false;
    result.config = last_good;
    result.warnings.push_back(ConfigWarning{
        "", "could not parse configuration: " + parsed.error +
                "; keeping last good config"});
    return result;
  }
  return ValidateConfig(parsed.value, last_good);
}

ControllerConfig ControllerConfigFromJson(const JsonValue& config) {
  const JsonValue& c = RequiredObject(config, "controller");
  ControllerConfig out;
  out.lookahead_time_sec = RequiredNumber(c, "lookaheadTimeSec");
  out.lookahead_base_m = RequiredNumber(c, "lookaheadBaseM");
  out.lookahead_min_m = RequiredNumber(c, "lookaheadMinM");
  out.lookahead_max_m = RequiredNumber(c, "lookaheadMaxM");
  out.speed_preview_sec = RequiredNumber(c, "speedPreviewSec");
  out.throttle_base = RequiredNumber(c, "throttleBase");
  out.throttle_kp = RequiredNumber(c, "throttleKp");
  out.brake_kp = RequiredNumber(c, "brakeKp");
  out.brake_deadband_mps = RequiredNumber(c, "brakeDeadbandMps");
  out.coast_throttle = RequiredNumber(c, "coastThrottle");
  out.k_yaw_damp = RequiredNumber(c, "kYawDamp");
  out.yaw_damping_max = RequiredNumber(c, "yawDampingMax");
  out.countersteer_gain = RequiredNumber(c, "countersteerGain");
  out.countersteer_max = RequiredNumber(c, "countersteerMax");
  out.stability_throttle_cut_min =
      RequiredNumber(c, "stabilityThrottleCutMin");
  out.stability_throttle_cut_max =
      RequiredNumber(c, "stabilityThrottleCutMax");
  out.slip_limit_rad = RequiredNumber(c, "slipLimitRad");
  out.yaw_error_limit = RequiredNumber(c, "yawErrorLimit");
  out.airborne_throttle_max = RequiredNumber(c, "airborneThrottleMax");
  out.dynamic_compensation_enabled =
      RequiredBool(c, "dynamicCompensationEnabled");
  out.lateral_accel_fraction = RequiredNumber(c, "lateralAccelFraction");
  out.tire_capacity_fraction = RequiredNumber(c, "tireCapacityFraction");
  out.steering_response_sec = RequiredNumber(c, "steeringResponseSec");
  out.max_yaw_accel_rad_per_sec2 =
      RequiredNumber(c, "maxYawAccelRadPerSec2");
  out.min_yaw_speed_mps = RequiredNumber(c, "minYawSpeedMps");
  out.traction_grip_fraction = RequiredNumber(c, "tractionGripFraction");
  out.traction_throttle_min = RequiredNumber(c, "tractionThrottleMin");
  out.traction_throttle_max = RequiredNumber(c, "tractionThrottleMax");
  out.adaptive_yaw_rate_gain = RequiredNumber(c, "adaptiveYawRateGain");
  out.adaptive_yaw_steer_max = RequiredNumber(c, "adaptiveYawSteerMax");
  return out;
}

DriverPolicyConfig DriverPolicyConfigFromJson(const JsonValue& config) {
  const JsonValue& section = RequiredObject(config, "driverSkill");
  DriverPolicyConfig out;
  out.enabled = RequiredBool(section, "enabled");
  out.skill = RequiredNumber(section, "skill");
  out.aggression = RequiredNumber(section, "aggression");
  out.corner_min_entry_speed_mps =
      RequiredNumber(section, "cornerMinEntrySpeedMps");
  out.anticipation_sec = RequiredNumber(section, "anticipationSec");
  out.mistake_rate_max = RequiredNumber(section, "mistakeRateMax");
  out.mistake_severity = RequiredNumber(section, "mistakeSeverity");
  out.mistake_fast_share = RequiredNumber(section, "mistakeFastShare");
  out.mistake_fast_gain = RequiredNumber(section, "mistakeFastGain");
  out.mistake_slow_loss = RequiredNumber(section, "mistakeSlowLoss");
  out.aggression_risk = RequiredNumber(section, "aggressionRisk");
  return out;
}

std::optional<DriverSettings> DriverSettingsFromJson(const JsonValue& config) {
  if (!config.IsObject()) return std::nullopt;
  const JsonValue* section = config.Find("driverSkill");
  if (section == nullptr || !section->IsObject()) return std::nullopt;
  const auto flag = [](const JsonValue* in, const char* key, bool* out) {
    const JsonValue* value = in->Find(key);
    if (value != nullptr && value->IsBool()) *out = value->AsBool();
  };
  const auto number = [](const JsonValue* in, const char* key, double most,
                         double* out) {
    const JsonValue* value = in->Find(key);
    if (value == nullptr || !value->IsNumber() ||
        !std::isfinite(value->AsNumber())) {
      return;
    }
    *out = std::min(most, std::max(0.0, value->AsNumber()));
  };
  DriverSettings out;
  DriverPolicyConfig& policy = out.policy;
  flag(section, "enabled", &policy.enabled);
  number(section, "skill", 1.0, &policy.skill);
  flag(section, "verstappen", &policy.extra_speed);
  if (policy.extra_speed) policy.skill = 1.0;
  flag(section, "funMode", &policy.fun_mode);
  number(section, "aggression", 1.0, &policy.aggression);
  number(section, "cornerMinEntrySpeedMps", 80.0,
         &policy.corner_min_entry_speed_mps);
  number(section, "anticipationSec", 1.0, &policy.anticipation_sec);
  number(section, "mistakeRateMax", 1.0, &policy.mistake_rate_max);
  number(section, "mistakeSeverity", 1.0, &policy.mistake_severity);
  number(section, "mistakeFastShare", 1.0, &policy.mistake_fast_share);
  number(section, "mistakeFastGain", 1.0, &policy.mistake_fast_gain);
  number(section, "mistakeSlowLoss", 1.0, &policy.mistake_slow_loss);
  number(section, "aggressionRisk", 1.0, &policy.aggression_risk);
  if (const JsonValue* field = config.Find("field");
      field != nullptr && field->IsObject()) {
    double seed = 0.0;
    number(field, "seed", 4294967295.0, &seed);
    out.seed = static_cast<std::uint32_t>(seed);
  }
  if (const JsonValue* native = config.Find("nativeCatchUp");
      native != nullptr && native->IsObject()) {
    flag(native, "disabled", &out.native_catchup_disabled);
  }
  return out;
}

RacingLineOptions LineConfig::RacingLine(double vehicle_half_width_m) const {
  RacingLineOptions options;
  options.vehicle_half_width_m = vehicle_half_width_m;
  options.edge_margin_m = edge_margin_m;
  options.levels = levels;
  options.iterations_per_level = iterations_per_level;
  return options;
}

LineConfig LineConfigFromJson(const JsonValue& config) {
  const JsonValue& line = RequiredObject(config, "line");
  LineConfig out;
  out.sample_spacing_m = RequiredNumber(line, "sampleSpacingM");
  out.edge_margin_m = RequiredNumber(line, "edgeMarginM");
  out.default_half_width_m = RequiredNumber(line, "defaultHalfWidthM");
  out.iterations_per_level =
      static_cast<int>(RequiredNumber(line, "itersPerLevel"));
  const JsonValue* levels = line.Find("levels");
  if (!levels || !levels->IsArray()) {
    throw std::invalid_argument("validated config is missing line.levels");
  }
  for (const JsonValue& level : levels->AsArray()) {
    if (!level.IsNumber()) {
      throw std::invalid_argument("validated config has invalid line.levels");
    }
    out.levels.push_back(static_cast<int>(level.AsNumber()));
  }
  return out;
}

}  // namespace race_ai::core
