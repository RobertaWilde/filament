/**
 * Evaluates lit materials with the cloth shading model. Similar to the standard
 * model, the cloth shading model is based on a Cook-Torrance microfacet model.
 * Its distribution and visibility terms are however very different to take into
 * account the softer apperance of many types of cloth. Some highly reflecting
 * fabrics like satin or leather should use the standard model instead.
 *
 * This shading model optionally models subsurface scattering events. The
 * computation of these events is not physically based but can add necessary
 * details to a material.
 */
vec3 surfaceShading(const PixelParams pixel, const Light light, float occlusion) {
#if defined(MATERIAL_HAS_DOUBLE_SIDED_CAPABILITY)
    // The decision table (material / double-sided flag / normal direction /
    // transmission coefficient) is evaluated before shading. The framework
    // already flips the tangent frame on back faces; this call additionally
    // guards against degenerate normals and computes the transmission.
    DoubleSidedClothParams clothParams =
            evaluateDoubleSidedCloth(pixel.clothThickness);
    vec3 n = clothParams.shadingNormal;
#else
    vec3 n = shading_normal;
#endif

    vec3 h = normalize(shading_view + light.l);
    float NoL = light.NoL;
    float NoH = saturate(dot(n, h));
    float LoH = saturate(dot(light.l, h));

    // specular BRDF
    float D = distributionCloth(pixel.roughness, NoH);
    float V = visibilityCloth(shading_NoV, NoL);
    vec3  F = pixel.f0;
    // Ignore pixel.energyCompensation since we use a different BRDF here
    vec3 Fr = (D * V) * F;

    // diffuse BRDF
    float diffuse = diffuse(pixel.roughness, shading_NoV, NoL, LoH);
#if defined(MATERIAL_HAS_SUBSURFACE_COLOR)
    // Energy conservative wrap diffuse to simulate subsurface scattering
    diffuse *= Fd_Wrap(NoL, 0.5);
#endif

    // We do not multiply the diffuse term by the Fresnel term as discussed in
    // Neubelt and Pettineo 2013, "Crafting a Next-gen Material Pipeline for The Order: 1886"
    // The effect is fairly subtle and not deemed worth the cost for mobile
    vec3 Fd = diffuse * pixel.diffuseColor;

#if defined(MATERIAL_HAS_DOUBLE_SIDED_CAPABILITY)
    // Thickness-based transmission: light coming from behind the fabric wraps
    // around the outward (back-facing) normal and is attenuated by the
    // thickness coefficient from the material / double-sided decision table.
    // Kept separate from Fd because the reflected path below is multiplied by
    // NoL, which vanishes for a light shining through the back of the cloth.
    vec3 transmitted = vec3(0.0);
    if (clothParams.transmission > 0.0) {
        float backNoL = saturate(dot(-n, light.l));
        float wrap = Fd_Wrap(backNoL, 0.5) * clothParams.transmission;
        transmitted = pixel.diffuseColor * Fd_Lambert() * wrap;
    }
#endif

#if defined(MATERIAL_HAS_SUBSURFACE_COLOR)
    // Cheap subsurface scatter
    Fd *= saturate(pixel.subsurfaceColor + NoL);

#if defined(HAS_COLORED_PENUMBRA)
    vec3 penumbraColor = Fd * saturate(pixel.subsurfaceColor);
    Fd = mix(penumbraColor, Fd, pow4(occlusion));
#endif

    // We need to apply NoL separately to the specular lobe since we already took
    // it into account in the diffuse lobe
    vec3 color = Fd + Fr * NoL;
    color *= light.colorIntensity.rgb * (light.colorIntensity.w * light.attenuation * occlusion);
#else
#if defined(HAS_COLORED_PENUMBRA)
    vec3 penumbraColor = min(vec3(1.0 / PI), Fd / max(2.0 * (1.0 - pixel.diffuseColor), vec3(FLT_EPS)));
    Fd = mix(penumbraColor, Fd, pow4(occlusion));
#endif

    vec3 color = Fd + Fr;
    color *= light.colorIntensity.rgb * (light.colorIntensity.w * light.attenuation * NoL * occlusion);
#endif

#if defined(MATERIAL_HAS_DOUBLE_SIDED_CAPABILITY)
    // Transmitted light does not depend on NoL: the back-face NoL is negative.
    color += transmitted * light.colorIntensity.rgb *
            (light.colorIntensity.w * light.attenuation * occlusion);
#endif

    return color;
}
