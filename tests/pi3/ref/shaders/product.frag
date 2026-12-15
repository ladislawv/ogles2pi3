/* A long product of comparisons of uniforms: in the order written it needs few
 * registers, as Mesa's scheduler orders it more than VC4 has, so it compiles only
 * with tools/v3dglslc/patches/0023 (compare_vc4p.sh). dEQP-GLES2's
 * uniform_api.random tests have such shaders. */
precision mediump float;
uniform mat4 m[10];
uniform ivec4 v[20];

float near(vec4 a)
{
    return (abs(a.x) < 0.05 ? 1.0 : 0.0) * (abs(a.y) < 0.05 ? 1.0 : 0.0) *
           (abs(a.z) < 0.05 ? 1.0 : 0.0) * (abs(a.w) < 0.05 ? 1.0 : 0.0);
}
float near4(mat4 a) { return near(a[0]) * near(a[1]) * near(a[2]) * near(a[3]); }
float same(ivec4 a) { return a == ivec4(0) ? 1.0 : 0.0; }

void main()
{
    float r = 1.0;
    r *= near4(m[0]);
    r *= same(v[0]);
    r *= near4(m[1]);
    r *= same(v[1]);
    r *= near4(m[2]);
    r *= same(v[2]);
    r *= near4(m[3]);
    r *= same(v[3]);
    r *= near4(m[4]);
    r *= same(v[4]);
    r *= near4(m[5]);
    r *= same(v[5]);
    r *= near4(m[6]);
    r *= same(v[6]);
    r *= near4(m[7]);
    r *= same(v[7]);
    r *= near4(m[8]);
    r *= same(v[8]);
    r *= near4(m[9]);
    r *= same(v[9]);
    r *= same(v[10]);
    r *= same(v[11]);
    r *= same(v[12]);
    r *= same(v[13]);
    r *= same(v[14]);
    r *= same(v[15]);
    r *= same(v[16]);
    r *= same(v[17]);
    r *= same(v[18]);
    r *= same(v[19]);
    gl_FragColor = vec4(r, r, r, 1.0);
}
