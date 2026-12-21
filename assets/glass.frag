uniform sampler2D wallpaper;
uniform sampler2D digits;
uniform vec2 viewport;
uniform vec2 crop;
uniform vec4 glass;
uniform vec4 clockBounds;
uniform float radius;
uniform float pixelScale;
uniform float time;
uniform float glassOpacity;
uniform float fieldMaterial;
uniform float fieldFocus;

vec3 sampleWallpaper(vec2 pixel) {
  vec2 uv = (pixel / viewport - 0.5) * crop + 0.5;
  float water = smoothstep(0.52, 0.94, uv.y);
  vec2 ripple = vec2(sin(uv.y * 115.0 + time * 1.7), cos(uv.x * 32.0 + time * 0.75));
  uv += ripple * water * 0.0015 * min(time, 1.0);
  return texture2D(wallpaper, uv).rgb;
}

float roundedBox(vec2 point, vec2 size, float curve) {
  vec2 q = abs(point) - size * 0.5 + curve;
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - curve;
}

vec2 lensPosition(vec2 center, vec3 normal, float depth) {
  vec3 ray = refract(vec3(0.0, 0.0, -1.0), normal, 1.0 / 1.49);
  return center + depth * ray.xy / -ray.z;
}

vec3 diffuseWallpaper(vec2 pixel, float spread, vec3 sharp) {
  vec2 step = vec2(spread, 0.0);
  vec3 axes = sampleWallpaper(pixel + step.xy) + sampleWallpaper(pixel - step.xy)
            + sampleWallpaper(pixel + step.yx) + sampleWallpaper(pixel - step.yx);
  vec2 diagonal = vec2(spread * 0.707107);
  vec2 other = vec2(diagonal.x, -diagonal.y);
  vec3 corners = sampleWallpaper(pixel + diagonal) + sampleWallpaper(pixel - diagonal)
               + sampleWallpaper(pixel + other) + sampleWallpaper(pixel - other);
  return (sharp * 4.0 + axes * 2.0 + corners) / 16.0;
}

vec3 clockGlass(vec2 pixel, vec3 backdrop) {
  vec2 local = pixel - clockBounds.xy;
  if (any(lessThan(local, vec2(0.0))) || any(greaterThanEqual(local, clockBounds.zw))) return backdrop;
  vec2 uv = local / clockBounds.zw;
  vec2 mask = texture2D(digits, uv).rg;
  if (mask.g < 0.004) return backdrop;

  // The blurred mask gives a smooth bevel normal around each digit and counter.
  vec2 dx = vec2(2.0 / clockBounds.z, 0.0);
  vec2 dy = vec2(0.0, 2.0 / clockBounds.w);
  vec2 slope = vec2(texture2D(digits, uv + dx).r - texture2D(digits, uv - dx).r,
                    texture2D(digits, uv + dy).r - texture2D(digits, uv - dy).r);
  vec3 normal = normalize(vec3(slope * 6.5, 1.0));
  vec3 color = sampleWallpaper(lensPosition(pixel, normal, clockBounds.w * 0.34));
  float light = max(0.0, dot(-normal.xy, normalize(vec2(-0.55, -1.0))));
  float rim = (1.0 - smoothstep(0.45, 0.9, mask.r)) * length(normal.xy);
  color = mix(color, vec3(0.80), 0.29);
  color += vec3(0.87) * (rim * 0.40 + light * light * 0.57);
  return mix(backdrop, color, mask.g);
}

vec2 boxNormal(vec2 local, vec2 size, float curve) {
  vec2 dx = vec2(1.0, 0.0);
  vec2 dy = vec2(0.0, 1.0);
  return normalize(vec2(
    roundedBox(local + dx, size, curve) - roundedBox(local - dx, size, curve),
    roundedBox(local + dy, size, curve) - roundedBox(local - dy, size, curve)
  ) + 0.0001);
}

vec3 glassSurface(vec2 pixel, vec3 backdrop) {
  if (glassOpacity < 0.002) return backdrop;
  vec2 local = pixel - glass.xy - glass.zw * 0.5;
  float distance = roundedBox(local, glass.zw, radius);
  if (distance > 0.0) {
    float reach = clamp(1.0 - distance / (radius * 0.7), 0.0, 1.0);
    return backdrop * (1.0 - reach * reach * glassOpacity * mix(0.09, 0.16, fieldMaterial));
  }

  vec2 outward = boxNormal(local, glass.zw, radius);
  float inset = -distance;
  float bevel = 1.0 - smoothstep(0.0, radius * mix(1.05, 0.65, fieldMaterial), inset);
  float thickness = mix(0.30, 1.0, glassOpacity);
  vec3 normal = normalize(vec3(-outward * bevel * mix(2.8, 2.1, fieldMaterial) * thickness, 1.0));
  vec2 light = normalize(vec2(-0.58, -1.0));
  vec2 center = pixel - local * 0.115 * thickness;

  // Sample the refracted backdrop first. Keep the rim sharp and diffuse the
  // image behind the controls, with a lighter treatment for the password field.
  vec2 source = lensPosition(center, normal, radius * mix(5.3, 3.9, fieldMaterial) * thickness);
  vec3 color = sampleWallpaper(source);
  float diffusion = smoothstep(0.16, 0.65, inset / radius) * mix(0.92, 0.70, fieldMaterial);
  if (diffusion > 0.0) {
    float spread = mix(5.5, 3.0, fieldMaterial) * pixelScale;
    color = mix(color, diffuseWallpaper(source, spread, color), diffusion);
  }
  color = mix(color, vec3(0.13), 0.12 + fieldMaterial * 0.19);

  // Fresnel reflection increases at grazing angles. Two broad lights catch
  // opposite edges, leaving the face clear enough to see the moving wallpaper.
  float fresnel = 0.035 + 0.965 * pow(1.0 - normal.z, 3.2);
  float topLight = pow(max(0.0, dot(outward, light)), 4.0);
  float bottomLight = pow(max(0.0, dot(outward, normalize(vec2(0.88, 1.0)))), 7.0);
  float rim = exp(-inset / (radius * 0.105));
  float sheenPosition = local.x / glass.z * 0.78 + local.y / glass.w * 0.22 + 0.5;
  float sheen = max(0.0, 1.0 - abs(sheenPosition - mix(-0.15, 1.12, glassOpacity)) * 3.4);
  float flare = sheen * sin(glassOpacity * 3.14159) * 0.40;
  color += vec3(fresnel * 0.30);
  color += vec3(rim * (topLight * 0.54 + bottomLight * 0.29));
  color = mix(color, vec3(0.65), fieldMaterial * fieldFocus * 0.19);
  color += vec3(0.80) * flare * (0.28 * bevel + rim);
  color += vec3(bevel * (1.0 - bevel) * topLight * 0.15);
  return mix(backdrop, color, glassOpacity * smoothstep(0.0, 1.4, inset));
}

void main() {
  vec2 pixel = vec2(gl_FragCoord.x, viewport.y - gl_FragCoord.y);
  vec3 backdrop = clockGlass(pixel, sampleWallpaper(pixel));
  gl_FragColor = vec4(glassSurface(pixel, backdrop), 1.0);
}
