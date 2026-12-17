package aiwnios.runtime;

/** Terminal I/O for the real guest prompt. Input is an owned C string or zero
 * on EOF. Output is a borrowed, NUL-terminated guest string. */
public interface GuestTerminal {
    long read(long message, long fallback, long flags) throws Throwable;
    void write(long string) throws Throwable;
    long unlock(long document) throws Throwable;

    default boolean showDirectory() {
        return false;
    }

    default void registerStrings(GuestStrings strings) {
    }
}
