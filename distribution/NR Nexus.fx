// The add-on runs Present NR on the technique event. No shader pass is needed.
technique NRNexus_Present <
    ui_label = "NR Nexus";
    ui_tooltip = "Leave unchecked for the recommended order: Present NR runs before ReShade effects. Only to change the order, drag this marker to the desired position, then enable it. Effects above it run before NR; effects below run after NR.";
>
{
}
