import java.util.Properties

plugins {
  id("com.android.application")
}

val keystorePropertiesFile = rootProject.file("key.properties")
val keystoreProperties = Properties()
val hasKeystoreProperties = keystorePropertiesFile.exists()

if (hasKeystoreProperties) {
  keystorePropertiesFile.inputStream().use { keystoreProperties.load(it) }
}

val hasReleaseKeystore = hasKeystoreProperties &&
  listOf("storeFile", "storePassword", "keyAlias", "keyPassword").all {
    !keystoreProperties.getProperty(it).isNullOrBlank()
  }

// The Model 3 core: "libretro" (default) builds libsuper3.so from
// Cores/Libretro-Supermodel (Supermodel with the ARM64 PowerPC JIT); "legacy"
// builds the original core from Src/. Set super3.model3Core in
// gradle.properties, or pass -Psuper3.model3Core=legacy.
val model3Core = (findProperty("super3.model3Core") as String?)?.trim()?.lowercase() ?: "libretro"
require(model3Core == "libretro" || model3Core == "legacy") {
  "super3.model3Core must be libretro or legacy, not '$model3Core'"
}

android {
  namespace = "com.izzy2lost.super3"
  compileSdk {
    version = release(37) { minorApiLevel = 2 }
  }
  buildToolsVersion = "37.0.0"
  ndkVersion = "30.0.16248370"

  defaultConfig {
    applicationId = "com.izzy2lost.super3"
    minSdk = 26
    targetSdk = 37

    // The Model 3 core libsuper3.so is built from: "libretro" or "legacy"
    buildConfigField("String", "MODEL3_CORE", "\"$model3Core\"")

    versionCode = 25
    versionName = "1.3.0"

    ndk {
      abiFilters += listOf("arm64-v8a")
      // Ships native symbols in the bundle so Play shows function names in native crashes.
      debugSymbolLevel = "FULL"
    }

    externalNativeBuild {
      cmake {
        cppFlags += listOf("-std=c++17", "-fexceptions", "-frtti")
        // Which Model 3 core libsuper3.so is built from (see model3Core above)
        arguments += "-DSUPER3_MODEL3_CORE=$model3Core"
      }
    }
  }

  signingConfigs {
    if (hasReleaseKeystore) {
      create("release") {
        storeFile = file(keystoreProperties.getProperty("storeFile"))
        storePassword = keystoreProperties.getProperty("storePassword")
        keyAlias = keystoreProperties.getProperty("keyAlias")
        keyPassword = keystoreProperties.getProperty("keyPassword")
      }
    }
  }

  buildTypes {
    debug {
      // Build the emulator cores optimized in debug builds too: unoptimized
      // (-O0) they run far below full speed, so games stutter and the sound
      // breaks up. Symbols are kept for debugging.
      externalNativeBuild {
        cmake {
          cFlags += "-O2"
          cppFlags += "-O2"
        }
      }
    }
    release {
      isMinifyEnabled = false
      proguardFiles(
        getDefaultProguardFile("proguard-android-optimize.txt"),
        "proguard-rules.pro"
      )
      if (hasReleaseKeystore) {
        signingConfig = signingConfigs.getByName("release")
      }
    }
  }

  externalNativeBuild {
    cmake {
      path = file("src/main/cpp/CMakeLists.txt")
      version = "3.30.3"
    }
  }

  buildFeatures {
    buildConfig = true
  }

  packaging {
    resources.excludes += setOf(
      "**/*.md",
      "META-INF/LICENSE*",
      "META-INF/NOTICE*"
    )
  }

  compileOptions {
    sourceCompatibility = JavaVersion.VERSION_21
    targetCompatibility = JavaVersion.VERSION_21
  }
}

// The Model 3 core's Games.xml, as the APK asset Model3Core/Config/Games.xml:
// it must match the core that is built (the libretro fork's ROM definitions
// differ from the original core's). AssetInstaller keeps the user root's
// Config/Games.xml in step with it, and the game list reads it.
abstract class CopyModel3CoreAssets : DefaultTask() {
  @get:InputFile abstract val gamesXml: RegularFileProperty
  @get:OutputDirectory abstract val outputDir: DirectoryProperty
  @get:Inject abstract val fs: FileSystemOperations

  @TaskAction
  fun copy() {
    fs.sync {
      into(outputDir)
      from(gamesXml) { into("Model3Core/Config") }
    }
  }
}

val copyModel3CoreAssets = tasks.register<CopyModel3CoreAssets>("copyModel3CoreAssets") {
  gamesXml.set(
    if (model3Core == "legacy") layout.projectDirectory.file("src/main/assets/Config/Games.xml")
    else rootProject.layout.projectDirectory.file("../Cores/Libretro-Supermodel/Config/Games.xml")
  )
}

// The second core's files (Model 1, Model 2, System 32), as APK assets under
// MultiCore/: Games.xml, Music.xml and Overlays from Cores/Supermodel/Config,
// its Assets, plus Android's own Supermodel.ini and controller database.
// Copied at build time so they always match the core that is built.
abstract class CopyMultiCoreAssets : DefaultTask() {
  @get:InputDirectory abstract val coreDir: DirectoryProperty
  @get:InputFile abstract val iniFile: RegularFileProperty
  @get:InputFile abstract val controllerDb: RegularFileProperty
  @get:InputFile abstract val inputDefaults: RegularFileProperty
  @get:OutputDirectory abstract val outputDir: DirectoryProperty
  @get:Inject abstract val fs: FileSystemOperations

  @TaskAction
  fun copy() {
    val core = coreDir.get().asFile
    fs.sync {
      into(outputDir)
      from(File(core, "Config")) {
        include("Games.xml", "Music.xml", "Overlays/**")
        into("MultiCore/Config")
      }
      from(File(core, "Assets")) { into("MultiCore/Assets") }
      from(iniFile) { into("MultiCore/Config") }
      from(controllerDb) { into("MultiCore/Config") }
      from(inputDefaults) { into("MultiCore/Config") }
    }
  }
}

val copyMultiCoreAssets = tasks.register<CopyMultiCoreAssets>("copyMultiCoreAssets") {
  coreDir.set(rootProject.layout.projectDirectory.dir("../Cores/Supermodel"))
  iniFile.set(layout.projectDirectory.file("src/multicore/Supermodel.ini"))
  controllerDb.set(layout.projectDirectory.file("src/main/assets/Config/gamecontrollerdb.txt"))
  inputDefaults.set(layout.projectDirectory.file("src/multicore/InputDefaults.ini"))
}

androidComponents {
  onVariants { variant ->
    variant.sources.assets?.addGeneratedSourceDirectory(copyMultiCoreAssets, CopyMultiCoreAssets::outputDir)
    variant.sources.assets?.addGeneratedSourceDirectory(copyModel3CoreAssets, CopyModel3CoreAssets::outputDir)
  }
}

kotlin {
  compilerOptions {
    jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_21)
  }
}

dependencies {
  implementation("androidx.core:core-ktx:1.15.0")
  implementation("androidx.appcompat:appcompat:1.7.0")
  implementation("androidx.constraintlayout:constraintlayout:2.1.4")
  implementation("androidx.documentfile:documentfile:1.0.1")
  implementation("androidx.recyclerview:recyclerview:1.4.0")
  implementation("com.google.android.material:material:1.14.0-alpha07")
}
