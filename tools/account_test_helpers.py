"""Type disposable fixture secrets only at the protected hidden prompt."""
import re
from context_menu_test import wait
def create_account(command, screen, name, password):
    command("clear")
    def clear_ready():
        rows=screen().splitlines()
        return bool(rows and re.fullmatch(r"root@kos:.*#\s*",rows[0]) and not any(line.strip() for line in rows[1:]))
    wait(clear_ready,"fresh account prompt",20)
    command("adduser "+name)
    wait(lambda:"New password:" in screen(),"hidden new-password prompt",20)
    command(password)
    wait(lambda:"Repeat password:" in screen(),"hidden repeat-password prompt",20)
    command(password)
    def completed():
        rows=screen().splitlines()
        for i,row in enumerate(rows):
            if row=="User added" and any(re.fullmatch(r"root@kos:.*#\s*",line) for line in rows[i+1:]):
                return True
        return False
    wait(completed,"account created and prompt restored",30)
    assert password not in screen(),"fixture password appeared in console"
