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
