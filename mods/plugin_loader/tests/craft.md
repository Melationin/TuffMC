# M4 production event checks

Build and run `plugin_craft_test` in a loader-enabled tree. Link
`tests/craft.cpp` with `tuff_protocol` and `tuff_allocator`. The hook units
are `src/world/block/entity/containers.cpp` and the three menu files
`crafting_menu.cpp`, `merchant_menu.cpp`, `station_menu.cpp` in
`src/network/container_menu/`. Each needs TUFF_PLUGIN_LOADER and the
repository root on its include path. The new bridge is header-only.

| Event | text | data | flags | editable integer value |
| --- | --- | --- | --- | --- |
| TP_CRAFT | result ID | recipe ID | 0 automatic, 2 player, 3 table | 1 through original yield |
| TP_TRADE | result ID | decimal merchant entity ID | zero-based offer index | 1 through original yield |
| TP_ENCHANT | input ID | comma-separated enchantment ID=level pairs | zero-based button | 1 through original charge |
| TP_FUEL | fuel ID | ingredient ID | 0 | burn ticks, 1 through 32767 |
| TP_SMELT | result ID | recipe ID | 0 | 1 through free output capacity |

All decisions run after native eligibility checks. No edit changes the item ID,
components, ingredient consumption per batch, merchant price, or number of recipe
uses. A smelt may explicitly award extra output within available space. Menu
capacity checks use the original preview. Enchant discounts preserve the
required level threshold, selected enchantments and native creative handling.
The button charge affects levels, survival lapis and the criterion. Burn time is
already halved where applicable. Denied fuel leaves the fuel stack untouched.
Denied smelting restarts the timer without refunding elapsed burn time.
Denied automatic crafting follows the failed-craft sound path.

The before event may veto. A veto has no after event. A non-integral value
accepted by the general numeric editor fails at the production boundary.
After success reports the recipe/payment commit. For cursor, throw and
hotbar paths the caller still has to deliver the returned stack. Downstream
item spawning and destruction of a crafter during dispensing are separate
operations without transactional rollback. Events are per batch, never for
previews. No events here cover campfires, anvils or non-menu merchant helpers.

The fixture binds ActionSink directly. It checks native world ticks, the
crafter callback, local player menu clicks and buttons, including a partial
shift-click sequence. No sockets, dynamic libraries, or saved worlds are
required. It does not exercise host dispatch, networking or client prediction.
