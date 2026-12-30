from oryn import Script, game, input


class PauseMenu(Script):
    """Belongs on the panel of the menu. Its buttons are found by their names."""
    def start(self):
        self.show(False)

    def on_load(self):
        self.show(False)

    def show(self, visible):
        self.entity.ui.visible = visible
        game.time_scale = 0 if visible else 1

    def update(self, dt):
        if input.pressed("Pause"):
            self.show(not self.entity.ui.visible)

    def on_click(self, event):
        if event.name == "Resume":
            self.show(False)
        elif event.name == "Save":
            game.save_game("Gem Hunt")
        elif event.name == "Load":
            game.load_game("Gem Hunt")
        elif event.name == "Quit":
            game.quit()
