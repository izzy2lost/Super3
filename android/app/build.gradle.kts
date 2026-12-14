import java.util.Properties

plugins {
  id("com.android.application")
  id("org.jetbrains.kotlin.android")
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
  compileSdk = 36
  buildToolsVersion = "36.1.0"
  ndkVersion = "30.0.15729638"

  defaultConfig {
    applicationId = "com.izzy2lost.super3"
    minSdk = 26
    targetSdk = 36

    versionCode = 23
    versionName = "1.2.2"

    ndk {
      abiFilters += listOf("arm64-v8a")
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
val multiCoreAssetsDir = layout.buildDirectory.dir("generated/multiCoreAssets")
val copyMultiCoreAssets by tasks.registering(Sync::class) {
  val core = rootProject.file("../Cores/Supermodel")
  into(multiCoreAssetsDir)
  from(File(core, "Config")) {
    include("Games.xml", "Music.xml", "Overlays/**")
    into("MultiCore/Config")
  }
  from(File(core, "Assets")) {
    into("MultiCore/Assets")
  }
  from(file("src/multicore/Supermodel.ini")) {
    into("MultiCore/Config")
  }
  from(file("src/main/assets/Config/gamecontrollerdb.txt")) {
    into("MultiCore/Config")
  }
}

android.sourceSets.getByName("main").assets.srcDir(multiCoreAssetsDir)
tasks.named("preBuild") { dependsOn(copyMultiCoreAssets) }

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
