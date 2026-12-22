# Crimson Desert Bulk Refine

Add **Bulk Refine** and **Refine to Max** actions to the blacksmith's **Refinement** menu in Crimson Desert on Steam for Windows. Ship it as a native `.asi` plugin for [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader).

**Download:** [Bulk Refine on Nexus Mods](https://www.nexusmods.com/crimsondesert/mods/4703)

- Read every equipment copy in the character's inventory and group exact duplicates.
- Merge same-level copies through the game's standard **Same Equipment** recipe as far as they go. Copies created during the batch are merged again in the same batch, for example two +0 copies and a +1 copy become one +2.
- Never use up equipped, locked, or customized copies. Skip any copy whose identity or protection status is unclear.
- Show every copy that goes in and every refined item that comes out before the player confirms.
- Apply each merge through the game's own item-exchange request, the one its refinement scene sends, so there is no per-item prompt or animation. Verify each result before continuing. Stop when the recipe is blocked, the smithy offers a different copy, or the result differs from the preview.
- **Refine to Max** takes one selected item, equipped or in the bag, as far as the player's materials allow. The player sees every material it will use and can choose a lower level first.

## Using it

1. Open **Refinement** at the smithy. Click **Bulk Refine** at the bottom left, press **F8**, or click both sticks together (**L3 + R3** on PlayStation, **LS + RS** on Xbox) on any tab. The plugin reads DualSense and DualShock 4 directly and also accepts XInput.
2. The preview lists each refined item on the right. The copies it consumes are bracketed on the left. Press **Cross / A**, **Enter**, or click **Refine all** to approve. Press **Circle / B** or **Esc**, or click **Cancel**, to dismiss the preview. Scroll with the D-pad, arrow keys, or mouse wheel.
3. One approval runs every refinement back to back, with no prompts or animations. Each takes about a tenth of a second. A panel at the bottom left shows how many are done. Hold **Circle / B** or **Esc**, or click the panel, to stop after the current refinement.
4. If nothing can be refined, a short notice appears and play continues.

### Refine to Max

1. Select an item on the **Equipped** or **Inventory** tab. Click **Refine to Max** at the bottom left, press **F9**, or hold both sticks together for half a second.
2. The panel opens at the highest level the materials reach, with what each material costs, how many are held, and how many are left. Use **D-pad left / right**, the arrow keys, or the arrow buttons to choose a lower level. A line below says what the next level is missing.
3. Press **Cross / A**, **Enter**, or click **Refine to +N** to approve. Press **Circle / B** or **Esc** to cancel. While it runs, hold **Circle / B** or **Esc**, or click the panel, to stop after the current level.

It uses only the smithy's materials recipes, never refinement tokens or spare copies, and never takes from locked stacks. Materials must be in an inventory the game itself allows for refinement, which includes the bag but not the camp warehouse.

To hide the button and turn off its shortcuts, create `BulkRefine.ini` beside the ASI and restart the game:

```ini
[BulkRefine]
RefineToMax=0
```

The buttons, previews, progress panel, and notices are borderless windows owned by the game and drawn to match its menus. They scale with the game's resolution.

## How it decides

The smithy pairs a target with the first other matching copy in bag order, so the plan pairs copies in that order. It works from the highest level down. Each new copy carries straight into the next level, where at most one other eligible copy waits. Before the preview opens, the plugin selects the first pair at each level in the live smithy and checks that the game offers the expected donor. A level whose offer differs is left out. A level the plan only reaches by merging, such as +4 when two +3 copies merge, is checked with a copy already at that level. The smithy lists Same Equipment for a copy even without a second one, so if it doesn't list it there (for example +4 equipment that needs materials to reach +5), the chain stops at that level. A level that holds a protected copy is skipped whenever the game could pick it as the donor.

Before each step, the plugin reselects the target and confirms that the game offers the exact planned donor and Same Equipment recipe. It then sends that one pair as the game's own exchange request and waits for the inventory receipt: the target and donor are gone, one eligible copy one level higher appears, and nothing else in the inventory has changed. The new copy's instance ID is then used for later steps. If no receipt arrives within five seconds, the batch stops. If the smithy still doesn't offer Same Equipment for a step 1.5 seconds after it is selected, the batch also stops, since the game won't merge that level. While a batch waits, it retries at most four times a second. `BulkRefine.log` beside the ASI records each outcome with a timestamp.

### How Refine to Max works

Each item has one materials recipe per level in the game's recipe table, so the plugin reads the costs of every remaining level up front and works out how many the materials cover. Before each level it reads the inventory again, checks that the smithy lists that exact recipe and cost for the item, and chooses stacks in inventory order. It then sends one exchange request and waits for the receipt: the same item one level higher, exactly the listed materials gone, and nothing else changed. Anything else stops the run.

These steps have their own code checks. If a game update breaks only them, Refine to Max turns itself off, the log says so, and Bulk Refine keeps working.

### How the request works

When the player confirms a refinement, the smithy stages the exchange (recipe, target item, consumed items) in the character's `ClientSelfContentsMiscActorComponent`. Partway through the scene, the scene calls the game's request builder, which sends `TrocTrItemExchangeByMultiChangeInfoReq` to the game's in-process server. The server applies the exchange and acknowledges each removed and added item. The plugin fills a private copy of that staged exchange with the recipe the smithy shows and the planned target and donor, then calls the same builder. The game's own component is never modified, and the game computes the recipe key, inventory keys, and item keys itself.

## Supported version

Crimson Desert **2.07.03** on Steam for Windows (executable **1.0.0.4090**, Steam build 27471360). The plugin checks the executable version, the game code it calls, and the exchange field offsets before enabling the smithy hooks. On any other version it stays off and writes the reason to `BulkRefine.log`.

To update an existing installation, close the game and replace `bin64\BulkRefine.asi`. Keep your existing ASI loader. After restarting, look for `native smithy hooks are active` in the latest entries of `bin64\BulkRefine.log`.

### Xbox PC / Microsoft Store debug build

The optional [Xbox PC debug build](https://www.nexusmods.com/crimsondesert/mods/4703?tab=files) targets `CrimsonDesert.exe` **1.0.0.4015** only. Compatibility is unconfirmed. This build logs the inventory, smithy and exchange checks and stays disabled if any fail. If all pass, it can perform real refinements.

Back up your save, close the game and replace your existing `BulkRefine.asi` with the debug copy. Keep only one copy installed. Open **Refinement** and press **F8**. Check the preview and cancel first. If you choose to test a real refinement, make sure the preview contains only the pair you intend to use. Please report what happened and include the lines starting at the latest `BulkRefine Xbox PC DEBUG` entry in `BulkRefine.log`.

## Building

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

To build the Xbox PC test separately, configure with `cmake -S . -B build/xbox-debug -A x64 -DBULK_REFINE_XBOX_DEBUG=ON`, then use `build/xbox-debug` in the build and test commands above. Both builds produce the same plugin filename.

`smithy_flow_test --render <folder>` saves the preview, progress, and notice panels as bitmaps.

To check a local installation, run `build\Release\smithy_flow_test.exe --check-smithy "C:\path\to\bin64\CrimsonDesert.exe"`. This checks the smithy, exchange, and recipe code without launching the game. With a save loaded, `build\Release\inventory_probe.exe (Get-Process CrimsonDesert).Id` checks the executable version and reads the character inventory twice. Add `--upgrade <instance ID>` to list a held item's materials recipes and the level its materials reach. None of these checks performs a refinement.

## Credits

English equipment and material names come from [Master Looter’s Steam item metadata](https://github.com/shin2344234/master-looter/blob/d8df567414d231ab6e54a8b1ab4f8f1c719f551f/mod/data/MasterLooter.items.tsv) (MIT License, © 2026 Seth). Names are stored by the game's stable item key, because updates renumber the item IDs. The preview shows the item ID when a name is unavailable.

## License

[PolyForm Noncommercial 1.0.0](LICENSE.md): you may read, build, modify, and share this project for any noncommercial purpose, but not sell it or use it to make money. Master Looter's item names stay under their MIT License; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
