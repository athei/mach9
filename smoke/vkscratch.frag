#version 450
// The draw case of smoke/vkscratch.c, the fragment shader of mesa#16923.
// Every loop is bounded, so it ends and writes red for any value of the
// private array numbers, which nothing writes; tree is written only in a
// branch that does not run. Both arrays are indexed dynamically, so
// KosmicKrisp puts them into its scratch array. vkscratch.frag.h is its
// SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkscratch_frag -o vkscratch.frag.h vkscratch.frag
layout(set = 0, binding = 0) uniform Params
{
    vec4 params;
} data;

layout(location = 0) out vec4 color;

int tree[10];
int numbers[10];

void main()
{
    float a = data.params.x;
    float b = data.params.y;
    while (a != b)
    {
        int count = int(data.params.z);
        int limiter = 0;
        do
        {
            if (limiter >= 4)
                break;
            limiter++;
            count++;
        } while (count != numbers[clamp(int(data.params.z), 0, 9)]);
        if (gl_FragCoord.x < 0.0)
        {
            if (tree[0] == -1)
            {
                tree[clamp(count, 0, 9)] = -1;
                return;
            }
            else
            {
                continue;
            }
        }
        vec4 backup;
        int count2 = int(data.params.z);
        int limiter2 = 0;
        do
        {
            if (limiter2 >= 4)
            {
                for (int rows = 2; rows <= 4; rows++)
                    color = backup;
                break;
            }
            limiter2++;
            count2++;
        } while (count2 != numbers[1]);
        backup = color;
        b = a;
    }
    color = vec4(1.0, 0.0, 0.0, 1.0);
}
