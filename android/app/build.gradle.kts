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

// The second core's files (Model 1, Model 2, System 32), as APK assets under
// MultiCore/: Games.xml, Music.xml and Overlays from Cores/Supermodel/Config,
// its Assets, plus Android's own Supermodel.ini and controller database.
// Copied at build time so they always match the core that is built.
abstract class CopyMultiCoreAssets : DefaultTask() {
  @get:InputDirectory abstract val coreDir: DirectoryProperty
  @get:InputFile abstract val iniFile: RegularFileProperty
  @get:InputFile abstract val controllerDb: RegularFileProperty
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
    }
  }
}

val copyMultiCoreAssets = tasks.register<CopyMultiCoreAssets>("copyMultiCoreAssets") {
  coreDir.set(rootProject.layout.projectDirectory.dir("../Cores/Supermodel"))
  iniFile.set(layout.projectDirectory.file("src/multicore/Supermodel.ini"))
  controllerDb.set(layout.projectDirectory.file("src/main/assets/Config/gamecontrollerdb.txt"))
}

androidComponents {
  onVariants { variant ->
    variant.sources.assets?.addGeneratedSourceDirectory(copyMultiCoreAssets, CopyMultiCoreAssets::outputDir)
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
