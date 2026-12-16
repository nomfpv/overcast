// Growing frost and breath fog on a coarse grid (mirrors IceCB in src/weather.h).
// ice texture: R = frost melted away (0 intact .. 1 clear), G = breath fog
cbuffer Ice : register(b5) {
    float4 gIceSeg;                                    // the cursor's wipe this frame: from, to in px
    float gIceRadius; float gIceBreathOn; float gIceFrost; float gIceTick;      // wipe radius, breathing now, cold 0..1, growth step in s (0 = none)
    float gIceDt; float gIceReach; float gIceWipe; float gIceVis;               // frame dt, cold reach in screen heights, wiping now, frost visible 0..1
    uint gIceStep; float gIceBreathVis; float gIceCursorOn; float gIcePad;
};
Texture2D<float4> gIceTex : register(t11);
