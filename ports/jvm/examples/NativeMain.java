import air.runtime.NativeMemory;

class NativeMain {
    public static void main(String[] args) {
        long p = NativeMemory.allocate(8);
        try {
            NativeMemory.store(p, 41, 8);
            System.out.println(SlopMemory.Bump(p));
        } finally {
            NativeMemory.free(p);
        }
    }
}
