# Stock slipstream

This branch only enables the slipstream mechanism already present in the game.

On game build 1.0.2.1, the supported build fingerprint used by the mod, the plugin
opens the stock switch at image RVA `0x0A4B9C38` while it is running. It records the
original value, sets the switch to `1`, checks the result, and applies it again if
another part of the game clears it. A normal plugin shutdown restores the recorded
value.

The plugin log reports the change once:

```text
stock_slipstream enabled=true rva=0xA4B9C38 original=0
```

There is no separate setting yet. This change does not reimplement the wake, override
its strength, add dirty air, or change engine power, drag or downforce. Testing and
tuning should measure Rockstar's mechanism as enabled by this switch before deciding
what, if anything, the mod should replace.

## Measurement logging

With `keepLogs` enabled, `stock_slipstream.log` samples every controlled car and the
manual player's car four times a second. Each record contains the game-list vehicle and
script identifier, the `players` flag, model, and `CVehicleECS_C01` offsets `+0x480`,
`+0x484`, `+0x488` and `+0x220`. The latter includes the active and extended slipstream
bits. The player's vehicle is found from the current `GET_VEHICLE_PED_IS_USING` reading
and matched to the game's nearby-vehicle list. Setting `recordWheelData` as well saves the
same player car through the raw `wheel_data.bin` writer with `players=1`.
