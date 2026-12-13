using System.Runtime.CompilerServices;

namespace RecompGame {
    public class Script {
        [MethodImpl(MethodImplOptions.InternalCall)]
        public static extern int EngineMul(int a, int b);

        public static int RunLogic(int x) {
            return EngineMul(x, 6) + 12;
        }
    }
}
