package aiwnios.runtime;

import java.util.concurrent.locks.LockSupport;
import javax.sound.sampled.AudioFormat;
import javax.sound.sampled.AudioSystem;
import javax.sound.sampled.LineUnavailableException;
import javax.sound.sampled.SourceDataLine;

/** Monophonic HCRT speaker. HolyC owns note timing and music state. */
final class GuestSpeaker implements AutoCloseable {
    static final int RATE = 48000;
    static final int FRAMES = 256;
    private static final AudioFormat FORMAT = new AudioFormat(RATE, 16, 1, true, false);
    private volatile long frequency;
    private long owner;
    private boolean closed;
    private Thread worker;
    private SourceDataLine output;

    synchronized void tone(long task, long hz) {
        if (closed)
            throw new IllegalStateException("Closed guest speaker");
        if (hz < 0)
            hz = 0;
        owner = hz == 0 ? 0 : task;
        frequency = hz;
        notifyAll();
        if (hz != 0 && worker == null) {
            worker = Thread.ofPlatform().daemon().name("aiwnios-speaker").start(this::play);
        }
    }

    synchronized void release(long task) {
        if (owner == task) {
            frequency = 0;
            owner = 0;
        }
    }

    private void play() {
        try (var line = AudioSystem.getSourceDataLine(FORMAT)) {
            line.open(FORMAT, FRAMES * 8);
            synchronized (this) {
                if (closed)
                    return;
                output = line;
                line.start();
            }
            byte[] data = new byte[FRAMES * 2];
            double phase = 0;
            long deadline = System.nanoTime();
            int silentBlocks = 0;
            while (!isClosed()) {
                if (silentBlocks == 16) {
                    synchronized (this) {
                        if (closed)
                            return;
                        line.stop();
                        while (!closed && frequency == 0)
                            wait();
                        if (closed)
                            return;
                        line.start();
                    }
                    silentBlocks = 0;
                    deadline = System.nanoTime();
                }
                long hz = frequency;
                silentBlocks = hz == 0 ? silentBlocks + 1 : 0;
                phase = render(data, phase, hz);
                if (line.write(data, 0, data.length) == 0)
                    break;
                // Hardware blocks once its queue is full. Virtual sinks may
                // accept writes instantly; don't spin or advance audio faster.
                deadline += FRAMES * 1_000_000_000L / RATE;
                long now = System.nanoTime();
                if (deadline > now)
                    LockSupport.parkNanos(deadline - now);
                else
                    deadline = now;
            }
        } catch (InterruptedException stopped) {
            Thread.currentThread().interrupt();
        } catch (LineUnavailableException | IllegalArgumentException noDevice) {
            // Like the native SDL backend, no output device must not stop the guest.
            System.err.println("Aiwnios speaker unavailable: " + noDevice.getMessage());
        }
    }

    private synchronized boolean isClosed() {
        return closed;
    }

    /** PCM16 little endian square wave matching the native speaker waveform. */
    static double render(byte[] data, double phase, long hz) {
        double advance = hz / (double) RATE;
        for (int i = 0; i < data.length; i += 2) {
            if (hz != 0) {
                phase += advance;
                phase -= Math.floor(phase);
            }
            int sample = hz == 0 ? 0 : phase < 0.5 ? 8192 : -8192;
            data[i] = (byte) sample;
            data[i + 1] = (byte) (sample >> 8);
        }
        return phase;
    }

    @Override
    public void close() {
        SourceDataLine line;
        synchronized (this) {
            closed = true;
            frequency = 0;
            owner = 0;
            notifyAll();
            line = output;
        }
        if (line != null)
            line.close();
    }
}
