using System.Runtime.CompilerServices;

namespace RecompGame {
    public class Script {
        public enum SmallIndex : ushort { Expected = 12345 }

        [MethodImpl(MethodImplOptions.InternalCall)]
        public static extern int EngineMul(int a, int b);

        [MethodImpl(MethodImplOptions.InternalCall)]
        public static extern int EnginePacked(int a, int b, int c, int d, int e, int f, int g, int h,
                                              int baseVertex, int lod, byte flags, SmallIndex index,
                                              int finalValue);

        public static int RunLogic(int x) {
            if (EnginePacked(1, 2, 3, 4, 5, 6, 7, 8, -321, 17, 0x9a, SmallIndex.Expected, 56789) != 1)
                return -1;
            return EngineMul(x, 6) + 12;
        }
    }
}
