plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.firemirror.personal"
    compileSdk = 30
    ndkVersion = "26.1.10909125"

    defaultConfig {
        applicationId = "com.firemirror.personal"
        minSdk = 28
        targetSdk = 30
        // CI passes its run number so every published APK installs as an update
        val build = (System.getenv("GITHUB_RUN_NUMBER") ?: "1").toInt()
        versionCode = build
        versionName = "1.0.$build"

        ndk {
            // Fire TV Stick 4K (2nd gen) runs ARM; both ABIs keep the APK working on 32- and 64-bit Fire OS.
            abiFilters += listOf("armeabi-v7a", "arm64-v8a")
        }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=none")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    signingConfigs {
        getByName("debug") {
            // A fixed, deliberately public debug key (password "android") kept in the repo, so an APK
            // built by any CI run installs over the previous one. Not a secret; personal use only.
            storeFile = file("debug.keystore")
            storePassword = "android"
            keyAlias = "androiddebugkey"
            keyPassword = "android"
        }
    }

    buildTypes {
        debug {
            signingConfig = signingConfigs.getByName("debug")
            // the published APK is the debug build: keep it small anyway
            isMinifyEnabled = false
        }
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    packaging {
        jniLibs {
            useLegacyPackaging = false
        }
    }

    testOptions {
        unitTests.isReturnDefaultValues = true
    }

    lint {
        // compileSdk 30 is a deliberate choice for Fire OS 8 (Android 11)
        disable += listOf("OldTargetApi", "ExpiredTargetSdkVersion", "GradleDependency")
        abortOnError = false
    }
}

dependencies {
    testImplementation("junit:junit:4.13.2")
}
