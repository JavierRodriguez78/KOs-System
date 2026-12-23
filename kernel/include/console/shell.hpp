#ifndef  __KOS__CONSOLE__SHELL_H
#define  __KOS__CONSOLE__SHELL_H

#include <common/types.hpp>
#include <lib/string.hpp>
#include <console/tty.hpp>
#include <drivers/keyboard/keyboard.hpp>
#include <drivers/keyboard/keyboard_handler.hpp>
#include <console/line_history.hpp>

using namespace kos::common;
using namespace kos::console;
using namespace kos::lib;
using namespace kos::drivers::keyboard;


namespace kos{
    namespace console{
        class Shell {
        public:
            bool CanScrollOutput() const { return mode == Mode::Normal && !pending && !running; }

            Shell();
            void Run(); // Main shell loop
            void InputChar(int8_t c); // Handle input from keyboard

        private:
            enum class Mode { LoginUser, LoginPass, Normal };
            Mode mode = Mode::Normal;
            static const int32_t BUFFER_SIZE = 256;
            int8_t buffer[BUFFER_SIZE];
            int32_t bufferIndex;
            bool lineOverflow = false;
            int8_t loginUser[32];
            int32_t loginUserLen = 0;
            int32_t retries_left = 3;
            uint32_t lock_until_ms = 0;
            // A line typed at the prompt is run by Run() in the shell's own
            // thread, never inside the keyboard interrupt that delivered Enter.
            int8_t pendingLine[BUFFER_SIZE];
            volatile bool pending = false;
            volatile bool running = false;
            LineHistory history;          // Up and Down at the prompt
            // Shows `line` at the prompt in place of what was typed
            void ReplaceLine(const char* line);
            void PrintPrompt();
            // Clears the screen and shows the logo and the login prompt
            void ShowLoginScreen(const char* notice = nullptr);
            void ExecuteCommand();
            void ExecuteCommand(const int8_t* command); // New overload to execute given command
        };

        class ShellKeyboardHandler : public KeyboardEventHandler{
            
            public:

                ShellKeyboardHandler();
                ~ShellKeyboardHandler();
                virtual void OnKeyDown(int8_t c);

            private:
            static TTY tty;
            static String string;

        };


        struct CommandEntry{
            const int8_t* name;
            void (*entry)();
        };

        class CommandRegistry{
            public:
                CommandRegistry() = default;
                ~CommandRegistry() = default;
                static void (*Find(const int8_t* name))();
                // Initialize and register built-in commands
                static void Init();
                static void PrintHardwareDiagnosticsHelp();
            
            private:
                static void Register(const int8_t* name, void (*entry)());
               
                
        };
    }
}
#endif