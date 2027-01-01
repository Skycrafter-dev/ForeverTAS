# Graphics

## Render {#render}

**In-game** draws the map as the game does, on a graphics card with Vulkan 1.2. **Simplified** draws each part of the map in its texture's colour, without lighting: light enough for any computer. Both come with ForeverTAS's downloads and with builds made from the source code (unless the In-game module was turned off) and show in the list only when they are there. **Neutral** draws the map in plain grey.

In Simplified, **Use the real car model** under Graphics shows the game's car shape instead of its collision shapes. It keeps Simplified shading and is off by default. If the render module can't supply the model, the collision shapes are still shown.

**Wireframe** draws the edges of the map's collision triangles, the ones the physics uses, on a dark ground. Each edge is coloured by how many triangles meet at its ends: blue where a few do, then green, orange and red, up to pink where 128 or more do. Spots where many meet are where uberbugs like to happen. What only the map editor shows of a block (a checkpoint's arrow and frame) isn't drawn. On Stadium maps, **The sphere around the stadium** (under Render) also draws the huge sphere, kilometres away, that closes the stadium in; it's off at first.

Turn on **Wireframe overlay** under Graphics to add the same coloured collision edges over the textures, in In-game and Simplified. The edges of moving blocks move with them. The collision edges can differ from the art. The setting is shared by both modes and off by default.

## Eco mode {#eco-mode}

In-game needs a lot of graphics memory, and a graphics card with too little of it can stop for a moment and restart. With **Eco mode** on, In-game loads only when you pick it under Render, never by itself: ForeverTAS starts in another view, and the cards of tabs, TASes and History rows show runs from above. In-game also lets go of its maps when you pick another view, and keeps no other tab's map. Eco mode is on by itself on a graphics card with less than 4 GB of memory; tick or untick it under Render to choose.

## Layers {#layers}

Everything the race view draws is a layer: runs, trajectories, targets, windows, markers. Each can be shown or hidden, coloured, sized, and drawn through blocks (seen behind walls). A pass you haven't shown or hidden yet is shown or hidden like the pass before it: hide pass 1 and the passes you add after it stay hidden.
