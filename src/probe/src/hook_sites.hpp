#pragma once

#include <cstddef>
#include <cstdint>

namespace race_ai::probe::hook_sites {

// Each ordinary detour must replace complete instructions. The gateway copies
// exactly the replacement region and resumes immediately after it, so ending a
// region inside an instruction corrupts both the gateway and the resumed code.
inline constexpr std::uint64_t kConfigWriterRva = 0x02E506E0u;
inline constexpr std::uint8_t kConfigWriterPrologue[] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x28,
};
inline constexpr std::size_t kConfigWriterPatchSize = sizeof(kConfigWriterPrologue);
static_assert(kConfigWriterPatchSize == 6,
              "include all of push rsi; push rdi; sub rsp, 0x28");

// Common base-driving command copier: copies a 32-byte command into the
// vehicle component at rcx+0x40, marks rcx+0x61, and returns. Both the native
// base AI and the rubber-modifier bridge use this exact function.
inline constexpr std::uint64_t kDriveCommandRva = 0x010488A0u;
inline constexpr std::uint8_t kDriveCommandPrologue[] = {
    0xc5, 0xfc, 0x10, 0x02,              // vmovups ymm0, [rdx]
    0xc5, 0xfc, 0x11, 0x41, 0x40,       // vmovups [rcx+0x40], ymm0
};
static_assert(sizeof(kDriveCommandPrologue) == 9);

// Scalar setters used by many vehicle behaviours and by the rubber bridge.
// Each accepts its value in xmm1. The first replaces a seven-byte rcx adjust;
// the second begins with an eight-byte scalar load from [rcx+0x464].
inline constexpr std::uint64_t kVehicleLimitSetterRva = 0x053E5EF0u;
inline constexpr std::uint8_t kVehicleLimitSetterPrologue[] = {
    0x48, 0x81, 0xc1, 0x00, 0x01, 0x00, 0x00,
};
inline constexpr std::uint64_t kVehicleScalarSetterRva = 0x01A7D940u;
inline constexpr std::uint8_t kVehicleScalarSetterPrologue[] = {
    0xc5, 0xfa, 0x10, 0x81, 0x64, 0x04, 0x00, 0x00,
};
// Vehicle-mission update. rcx is the AI task, rdx the vehicle entity, and
// [rcx+0x20] is the lower-level controller observed by the speed setter.
// Replacing five pushes and the stack adjustment covers complete instructions.
inline constexpr std::uint64_t kVehicleMissionUpdateRva = 0x010488C0u;
inline constexpr std::uint8_t kVehicleMissionUpdatePrologue[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x50,
};
// Two sibling mission handlers reach the same longitudinal controller setter.
// Race AI used neither 0x010488C0 in v0.16, so capture all three read-only
// entry points and let the per-vehicle gate choose whichever path is active.
inline constexpr std::uint64_t kVehicleMissionUpdateBRva = 0x01049B00u;
inline constexpr std::uint8_t kVehicleMissionUpdateBPrologue[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
};
inline constexpr std::uint64_t kVehicleMissionUpdateCRva = 0x0104A4C0u;
inline constexpr std::uint8_t kVehicleMissionUpdateCPrologue[] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20,
};
static_assert(sizeof(kVehicleLimitSetterPrologue) == 7);
static_assert(sizeof(kVehicleScalarSetterPrologue) == 8);
static_assert(sizeof(kVehicleMissionUpdatePrologue) == 10);
static_assert(sizeof(kVehicleMissionUpdateBPrologue) == 10);
static_assert(sizeof(kVehicleMissionUpdateCPrologue) == 7);

// Mode A passive call-boundary discovery. All seven entry points are 16-byte
// aligned in build 1.0.2.1 and each replacement region ends on an instruction
// boundary.
inline constexpr std::uint64_t kRaceUpdateModeARva = 0x01806760u;
inline constexpr std::uint8_t kRaceUpdateModeAPrologue[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
    0x55, 0x53, 0x48, 0x81, 0xec, 0xc8, 0x02, 0x00, 0x00};
inline constexpr std::uint64_t kRacePhase1ModeARva = 0x0180A7B0u;
inline constexpr std::uint8_t kRacePhase1ModeAPrologue[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xec, 0xb0,
    0x00, 0x00, 0x00};
inline constexpr std::uint64_t kRacePhase0ModeARva = 0x0180B1D0u;
inline constexpr std::uint8_t kRacePhase0ModeAPrologue[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x50};
inline constexpr std::uint64_t kForceHelperModeARva = 0x051B1200u;
inline constexpr std::uint8_t kForceHelperModeAPrologue[] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x68};
inline constexpr std::uint64_t kSpeedApplyModeARva = 0x054155C0u;
inline constexpr std::uint8_t kSpeedApplyModeAPrologue[] = {
    0x48, 0x83, 0xec, 0x48, 0x8a, 0x84, 0x24, 0x80, 0x00, 0x00,
    0x00};
inline constexpr std::uint64_t kSpeedCommitModeARva = 0x05415720u;
inline constexpr std::uint8_t kSpeedCommitModeAPrologue[] = {
    0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x68};
inline constexpr std::uint64_t kControlCoreModeARva = 0x051AFEE0u;
inline constexpr std::uint8_t kControlCoreModeAPrologue[] = {
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x88, 0x00,
    0x00, 0x00};
// Native driver update used by race and ambient AI. rcx is controller+0x2a0,
// [rcx+0x38] is the vehicle pointer passed to the final apply wrappers, and
// this routine evaluates the requested path/speed into actual driving calls.
inline constexpr std::uint64_t kControllerUpdateModeARva = 0x08ED1C0u;
inline constexpr std::uint8_t kControllerUpdateModeAPrologue[] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81,
    0xec, 0x08, 0x01, 0x00, 0x00};
// Three final driver outputs applied directly to the vehicle entity. Each
// receives rcx=vehicle and its continuous value in xmm1 (the last also takes
// edx as an explicit zero flag).
inline constexpr std::uint64_t kDriveOutputAModeARva = 0x05415650u;
inline constexpr std::uint8_t kDriveOutputAModeAPrologue[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x60};
inline constexpr std::uint64_t kDriveOutputBModeARva = 0x05299B70u;
inline constexpr std::uint8_t kDriveOutputBModeAPrologue[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xec, 0x60};
inline constexpr std::uint64_t kDriveOutputFlagModeARva = 0x05299B00u;
inline constexpr std::uint8_t kDriveOutputFlagModeAPrologue[] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x40};
// Where the speed setter returns to when it is called for a racing driver and
// for ordinary traffic. Exactly the 15 opponents, plus the player's car while the
// game drives it to the start, use the first.
inline constexpr std::uint64_t kRaceSpeedReturnRva = 0x01806D77u;
inline constexpr std::uint64_t kTrafficSpeedReturnRva = 0x002F2683u;
// Puts a marker on the map. Its first argument is the marker type, and those of
// races are in race_feed.hpp.
inline constexpr std::uint64_t kBlipAddForCoordsRva = 0x044BBFE0u;
// Where the game keeps the parts of its entities. An entity's number picks a row in
// a table, a fixed column there the part's number in that part's own store
// (kPhysicsPartLookup is the game's own way to a car's physics part).
inline constexpr std::uint64_t kPhysicsPartLookupRva = 0x04DA0DF0u;
inline constexpr std::uint8_t kPhysicsPartLookup[] = {
    0x89, 0xc8, 0x25, 0x00, 0x00, 0x3e, 0x00, 0x3d, 0x00, 0x00, 0x04, 0x00};
inline constexpr std::uint64_t kPartColumnsRva = 0x0ABBDFE4u;
inline constexpr std::uint64_t kPartTableRva = 0x0ABBDFF0u;
inline constexpr std::uint64_t kPartStoresRva = 0x0ABBE000u;
inline constexpr std::uint64_t kGameTimeMsRva = 0x0ABBEF40u;
// VEHICLE::SET_ENABLE_VEHICLE_SLIPSTREAMING (0x20D901CF8C0E1B09), which the game's
// scripts call at the first place, copies its boolean to the second. The game's
// slipstream code looks there: a switch for every vehicle, not a strength.
inline constexpr std::uint64_t kSlipstreamNativeRva = 0x04A8F420u;
inline constexpr std::uint64_t kStockSlipstreamEnabledRva = 0x0A4B9C38u;
// The game's way to a car's part 0x12, with its nitrous (docs/NITROUS.md). VISE
// (MIT) published the whole function instruction by instruction.
inline constexpr std::uint64_t kNitrousPartLookupRva = 0x050572A0u;
// Points at the game's list of all its vehicles, driven or not (VehicleListHead).
inline constexpr std::uint64_t kVehicleListRva = 0x0ABBE8C8u;
// The weather: how hard it rains, how wet the road is, its puddles, and the value
// the game's own _SET_WEATHER_WETNESS_OVERRIDE writes (below zero: none).
inline constexpr std::uint64_t kRainLevelRva = 0x0AB46204u;
inline constexpr std::uint64_t kRoadWetnessRva = 0x0AB46220u;
inline constexpr std::uint64_t kPuddlesRva = 0x0AB4622Cu;
inline constexpr std::uint64_t kWetnessOverrideRva = 0x0AB46410u;
// The game's view-mode object, race_camera.cpp. All of it is public knowledge of
// this build: ChuangHoward902/first-person-native and Kerosene (both MIT) for the
// object, its two fields and the switch, DriveView (MIT) for the function that
// finds the object, VISE (MIT) for the picture's camera.
// The whole function: answers with the object, or with nothing while there is none.
inline constexpr std::uint64_t kViewObjectRva = 0x05073C20u;
inline constexpr std::uint8_t kViewObjectCode[] = {
    0x48, 0x83, 0xec, 0x28, 0xe8, 0xa7, 0x00, 0x00, 0x00, 0x84,
    0xc0, 0x74, 0x09, 0x48, 0x83, 0xc4, 0x28, 0xe9, 0x0a, 0x00,
    0x00, 0x00, 0x31, 0xc0, 0x48, 0x83, 0xc4, 0x28, 0xc3};
inline constexpr std::uint64_t kViewTableRva = 0x065B7D70u;
// The object's sixth function is its update, which calls the switch below.
inline constexpr std::uint64_t kViewUpdateRva = 0x042240E0u;
// The switch reads the one-time request at +0xa4 and the lasting one at +0xa8,
// and compares the mode shown, at +0x98, with 2 for first person.
inline constexpr std::uint64_t kViewSwitchRva = 0x00AA00F0u;
inline constexpr std::uint8_t kViewSwitchCode[] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xce, 0x8b,
    0x89, 0xa4, 0x00, 0x00, 0x00, 0x8b, 0x9e, 0xa8, 0x00, 0x00, 0x00};
inline constexpr std::uint64_t kViewCompareRva = kViewSwitchRva + 0x41u;
inline constexpr std::uint8_t kViewCompareCode[] = {0x83, 0xbe, 0x98, 0x00,
                                                    0x00, 0x00, 0x02};
inline constexpr std::uint64_t kViewShown = 0x98;
inline constexpr std::uint64_t kViewRequest = 0xa8;
// The camera the last picture was made with. Only read, for the discovery log.
inline constexpr std::uint64_t kPictureCameraRva = 0x0A02CF40u;
static_assert(sizeof(kViewObjectCode) == 29);
static_assert(sizeof(kViewSwitchCode) == 22);
static_assert(sizeof(kRaceUpdateModeAPrologue) == 19);
static_assert(sizeof(kRacePhase1ModeAPrologue) == 13);
static_assert(sizeof(kRacePhase0ModeAPrologue) == 10);
static_assert(sizeof(kForceHelperModeAPrologue) == 6);
static_assert(sizeof(kSpeedApplyModeAPrologue) == 11);
static_assert(sizeof(kSpeedCommitModeAPrologue) == 8);
static_assert(sizeof(kControlCoreModeAPrologue) == 12);
static_assert(sizeof(kControllerUpdateModeAPrologue) == 15);
static_assert(sizeof(kDriveOutputAModeAPrologue) == 10);
static_assert(sizeof(kDriveOutputBModeAPrologue) == 10);
static_assert(sizeof(kDriveOutputFlagModeAPrologue) == 7);

}  // namespace race_ai::probe::hook_sites
