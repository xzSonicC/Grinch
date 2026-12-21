package grinch.fabric;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HexFormat;
import java.util.Locale;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.loader.api.FabricLoader;

public final class GrinchClient implements ClientModInitializer {
    private static final System.Logger LOG = System.getLogger("Grinch");
    private static final String DLL_NAME = "grinch-fabric-native.dll";
    private static final String DLL_RESOURCE = "/native/windows-x86_64/" + DLL_NAME;
    private static boolean active;
    private static boolean ready;

    @Override
    public void onInitializeClient() {
        String os = System.getProperty("os.name", "").toLowerCase(Locale.ROOT);
        String arch = System.getProperty("os.arch", "").toLowerCase(Locale.ROOT);
        if (!os.startsWith("windows") || !(arch.equals("amd64") || arch.equals("x86_64"))) {
            LOG.log(System.Logger.Level.WARNING, "Grinch requires 64-bit Java on Windows x64.");
            return;
        }

        FabricLoader loader = FabricLoader.getInstance();
        try {
            Path nativeLibrary = materializeLibrary(loader.getConfigDir().resolve("grinch").resolve("native"));
            System.load(nativeLibrary.toString());
            nativeStart(GrinchClient.class.getClassLoader());
            active = true;
            LOG.log(System.Logger.Level.INFO, "Grinch native library loaded. Waiting for the first Minecraft frame.");
        } catch (IOException | LinkageError | RuntimeException e) {
            LOG.log(System.Logger.Level.ERROR, "Grinch could not start in this Minecraft profile.", e);
        }
    }

    public static void beforePresent() {
        if (!active) return;
        try {
            int status = nativeFrame();
            if (status == 1 && !ready) {
                ready = true;
                LOG.log(System.Logger.Level.INFO, "Grinch is ready. Right Shift opens the menu by default.");
            } else if (status < 0) {
                LOG.log(System.Logger.Level.ERROR, "Grinch could not initialize the game adapter or OpenGL presenter.");
                stop();
            }
        } catch (LinkageError | RuntimeException e) {
            LOG.log(System.Logger.Level.ERROR, "Grinch stopped after a rendering error.", e);
            stop();
        }
    }

    public static void stop() {
        if (!active) return;
        active = false;
        ready = false;
        try {
            nativeStop();
        } catch (LinkageError | RuntimeException e) {
            LOG.log(System.Logger.Level.ERROR, "Grinch could not finish shutdown.", e);
        }
    }

    public static void cameraUpdated(Object camera) {
        if (ready) nativeCameraUpdated(camera);
    }

    public static boolean turnCamera(Object entity, double dx, double dy) {
        return ready && nativeTurnCamera(entity, dx, dy);
    }

    private static Path materializeLibrary(Path cache) throws IOException {
        byte[] bundledDll;
        try (InputStream in = GrinchClient.class.getResourceAsStream(DLL_RESOURCE)) {
            if (in == null) throw new IOException("Missing bundled library " + DLL_RESOURCE);
            bundledDll = in.readAllBytes();
        }
        byte[] hash = sha256(bundledDll);
        Path directory = cache.toAbsolutePath().resolve(HexFormat.of().formatHex(hash));
        Files.createDirectories(directory);
        Path dll = directory.resolve(DLL_NAME);
        if (!Files.exists(dll)) {
            Path staged = Files.createTempFile(directory, "grinch-native-", ".tmp");
            try {
                Files.write(staged, bundledDll);
                try {
                    Files.move(staged, dll);
                } catch (FileAlreadyExistsException e) {
                    // Another instance populated this digest's cache first.
                    // The contents are verified before loading below.
                }
            } finally {
                Files.deleteIfExists(staged);
            }
        }
        if (!MessageDigest.isEqual(hash, sha256(Files.readAllBytes(dll)))) {
            throw new IOException("Grinch's cached library is damaged. Remove " + dll + " and restart Minecraft.");
        }
        return dll;
    }

    private static byte[] sha256(byte[] bytes) {
        try {
            return MessageDigest.getInstance("SHA-256").digest(bytes);
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException("SHA-256 is unavailable.", e);
        }
    }

    private static native void nativeStart(ClassLoader loader);
    private static native int nativeFrame();
    private static native void nativeCameraUpdated(Object camera);
    private static native boolean nativeTurnCamera(Object entity, double dx, double dy);
    private static native void nativeStop();
}
