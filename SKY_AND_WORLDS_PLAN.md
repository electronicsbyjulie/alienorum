# Sky & Worlds dialog and saved scenes

The dialog gives backyard stargazers a direct route to their local sky and puts world exploration within reach. Saved scenes let observers resume an eclipse, a visit to an exoplanet, or another particular view. Implementation starts on the branch the developer designates.

Developer note: a panel is fixed to a designated spot on the screen. A movable in-app window is referred to internally in code as a dialog; either term can work for the UI, the developer's word choice is a suggestion.

## 1. Sky & Worlds dialog

- Open a small, non-modal **Sky & Worlds (F9)** dialog when the observer enters planetfall view (`vm_horizon`). Place it near the lower right edge but leave it movable and allow panning and zooming while it is open. F9 is available; populate its empty handler with the code to show the dialog. [Keyboard handler](src/inputs.cpp#L1731)
- Place buttons **Tonight** and **Return to Present (@)** side by side. Give Tonight a keyboard shortcut that works even with the dialog closed and indicate the shortcut in the button text. Wire **Return to Present (@)** to the existing `@` command so it resets the time from the observer's current location and view. Add **System Explorer** and **Stellar Neighborhood** buttons that invoke their existing commands. [Menu commands](src/inputs.cpp#L549)
- Give **Show Clouds** and **Show Terrain** checkboxes the same state and update paths as Ctrl+C and Ctrl+T. Keep the shortcuts, menu items, and dialog checkboxes in sync at runtime. [Display controls](src/inputs.cpp#L676)
- Give the dialog a top-right **X** that closes it, disables automatic opening, and persists that preference across restarts by writing the user.json file. F9 and the menu command can toggle opening it (like S and N do for the respective panels) while preserving the preference. Add a menu checkbox **Show Sky & Worlds dialog on entering planetfall view** in the first grouping of the Show menu without assigning it a shortcut.
- Use lowercase **planetfall** in new UI copy and in the shared mode label used by the **View** menu and status dropdown. Ensure all view modes are shown only in lowercase, and that the old name "horizon" is replaced in every user-visible place with "planetfall". Use the existing time readout. The new dialog follows the same visibility behavior as existing dialogs (Stellar Neighborhood, Edit Object, etc.). [Shared mode label](src/classes/misc.cpp#L43)

## 2. Tonight

- Go to Earth at the saved home latitude/longitude location from `user.json` in planetfall view. Use the simulation's current Julian date (JD) as the starting time and evaluate sunlight at the observing location.
- Turn off **Show Clouds** and **Show Terrain** when running **Tonight** to clear clouds and trees from the observing view and skip their rendering work. The display controls let observers turn either layer back on.
- Keep the current time if between midnight and dawn and after evening civil twilight has ended. During daylight or evening civil twilight, advance to the evening's end of astronomical twilight, when the center of the Sun reaches 18° below the horizon. Never skip backward in time; write a regression test to ensure this. [U.S. Naval Observatory twilight definitions](https://aa.usno.navy.mil/faq/RST_defs)
- If a jump is called for and there is no astronomical darkness that night, advance to the start of astronomical twilight, or if that is also absent, advance to local solar midnight. This covers nights with twilight throughout and the midnight Sun. Apply a time jump only if its target JD is later than the starting JD. Leave the cod ein place that keeps `simnow` continuing at the normal clock rate.

## 3. Save and open scenes

- Add **Save Scene…** and **Open Scene…** to the **File** menu in every view mode. Use the file picker label **Alienorum Scene** for `.scene` files. **Save Snapshot** remains the image command.
- Capture the exact JD, observer location and `whereami` object, view mode, camera orientation and zoom, latitude and longitude in planetfall, applicable selection and tracking, and the view and display settings. Inventory the state used by each view mode, including labels, overlays, clouds, and terrain. On open, restore the saved JD and begin advancing immediately at the normal rate.
- For the observer's object, save a reference with its name, `origname`, type, orbit center name and orbital period where applicable, and source universe when available. Use the same reference scheme for applicable selection and tracking.
- For an exact name match, verify the type and orbit center where known. If that fails, try `origname` and the available orbital details. Compare periods with a tolerance for rounding and catalog updates. Test with same-name objects such as Atlas.
- Parse and validate the file and resolve object references before applying any state. If the observer object is missing or ambiguous, name it and its source universe when known, and leave the current scene intact. A user-added object can be restored once its universe is loaded.

## 4. Universe and catalog files

- Keep `user.json` as the hand-editable settings file. Use `.univ` for new universe files, `.scene` for scene files, and `.json` for catalogs and existing population companions. Keep JSON as the file format. Use the versioned `$universe` manifest to identify new `.univ` files and add document type and version fields to newly written scenes and catalogs. Preserve the existing population companion formats and keep reading legacy unversioned universe and catalog files.
- Filter file pickers by the formats each command accepts. Check the document type on open so a renamed file still produces a clear explanation if it is opened through the wrong command.
- Make `default.univ` the destination for default universe saves and label the F2 menu command **Load Default Universe**. F2 opens `default.univ` when it exists and falls back to `universe.json` when it is absent. The first save after upgrading writes `default.univ` and leaves the legacy file in place. Apply the same default-file lookup during startup. [Default load entry point](src/inputs.cpp#L1651), [Default save path](src/loaders.cpp#L977)
- Offer `.univ` through **Save Universe As…** and accept it through **Load Universe…** (F4). F4 continues to accept legacy universe JSON and population companion files.
- Update the README's universe-saving section to reflect the new filenames, the F2 fallback, and what **Save Universe As…** writes. Preserve the existing wording and practical examples wherever they still apply. [Universe-saving documentation](README.md#L194)

## 5. Verification

- Open the panel through normal planetfall entry, F9, and the menu. Verify that X dismissal survives a restart, a manual reopen preserves the preference, and the settings checkbox restores automatic opening. Check that the wording is legible and that both explorers open through their panel buttons.
- Toggle clouds and terrain through the dialog, menu, and shortcuts and check both the displayed state and the scene. Verify that the dialog follows the same visibility behavior as existing dialogs when pressing `!`.
- Exercise **Tonight** at noon, during evening civil twilight, after civil twilight, and before dawn. Include high-latitude evenings with sunset but no astronomical darkness, with and without astronomical twilight, and include a midnight-Sun case. Verify the target times against independent solar-position expectations. Verify that **Return to Present (@)** restores the current time from the same location and view.
- Round-trip an Earth eclipse scene, an exoplanet surface scene, and scenes in other view modes besides planetfall. Check the restored display, tracking, and advancing clock. Cover same-name objects, a missing universe, ambiguous references, wrong document types, unsupported versions, and legacy universe loading. Confirm that a failed scene open leaves the current view intact.
- Add focused regression coverage alongside the existing tests. Measure initial app load under the project’s normal startup conditions.
