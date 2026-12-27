# Main-menu button for TimeSplitters 2

The TimeSplitters 2 module adds a button to Homefront's own main menu by overriding
`libs/ui/config/navigation_singleplayer.xml`. That file belongs to the game, so it is not in this repository.
To rebuild it from your own copy, with the data dump from the main README in place:

1. `py tools/assets/modtool.py add hftr_timesplitters2 libs/ui/config/navigation_singleplayer.xml`
2. In `<Screen name="main">`, add this line above the `@menu_btn_extras` button:

   ```xml
   <Button caption="TIMESPLITTERS 2" tooltip="Play the hidden TimeSplitters 2 (HF mod menu)" action="cmd" param="hf_ts2" />
   ```
3. `py tools/assets/modtool.py build hftr_timesplitters2`
4. Copy the result from `<game>\Mods\hftr_timesplitters2` to `build\moddata\hftr_timesplitters2`, where
   `hfctl install` and `tools\package.ps1` pick it up.

Everything else in the module works without this step; `hf_ts2` is a console command it registers itself.
