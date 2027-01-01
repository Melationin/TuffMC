# M4 physics events (ABI 1.3)

All four events use the existing synchronous World binding. Before may veto.
A veto has no after callback. After an accepted decision, check the result
on the read-only after event. The action ID pairs the two phases. Host access
denies world writes from event callbacks. Each event describes one decision,
not an undo log or a persistent override.

| Kind | Position and payload | Decision and effect |
|---|---|---|
| TP_REDSTONE | pos = block, text = block ID, flags = old strength, value = proposed strength | TP_EDIT_VALUE only. Integral 0..15 on pure power transitions and comparator output. Lever, button, binary plate, repeater and redstone torch accept only 0 or 15. Invalid edits and retaining old strength fail without writing. |
| TP_PISTON | pos = base, destination = arm cell, text = base ID, flags = native event type (0 extend, 1 retract, 2 short retract), value = extending | After power check and extension feasibility, before movement, destruction or finalizing an existing moving head. After reports the block event result, before animation completes. |
| TP_FLOW | pos = origin, destination = adjacent cell, text = fluid ID, data = displaced block ID, flags = Direction, value = proposed amount | One decision per selected downward or horizontal edge before mixing, loot, fizz or waterlogging. A veto skips that edge. It does not recompute slope routing. Level decay, contact conversions outside spread and bucket use have separate semantics. |
| TP_BLOCK_SET | pos = write target, text = new block ID, data = old block ID, value = proposed state ID, flags = native update flags | Outer loaded, non-identical World write, including destroy and shape destruction before loot. Result follows native setBlock. No general state edit. TP_BLOCK_CHANGE remains the original client-update observation and may precede the result. |

Compound operations own their internal writes. Use TP_PLACE for both player
placement cells, TP_BUCKET for the raycast/fallback cell or cauldron, the
mining events for player destruction and TP_INTERACT for block interaction.
Piston movement and completion, flow, comparator output and synchronous
cascades suppress individual TP_BLOCK_SET vetoes. This does not suppress
TP_BLOCK_CHANGE or independent signal decisions. Other compound writers
must establish their own preflight and PhysicsCommit before side effects.
An individual write veto cannot roll back earlier drops or inventory changes
in an unrelated caller. No coverage claim for every redstone consumer,
tripwire network, phase transition, bulk import or world generation.

Build with TUFF_PLUGIN_LOADER on block_updates.cpp, piston.cpp, diode.cpp,
fluid_flow.cpp and existing player and item hooks. No additional production
translation unit. Test via plugin_physics_events_test. This exercises the
native World and player controllers through ActionSink, without TCP or a
dynamic plugin.
