from oryn import Entity, Script, game


class Hunt(Script):
    """The rules of the game: counts the gems, opens the door, and ends the game."""
    goal = 5                      # points that open the door
    display: Entity | None = None  # the text with the score
    door: Entity | None = None     # opens when all gems are found
    finish: Entity | None = None   # the area behind the door

    def start(self):
        self.score = 0
        self.won = False
        self.show()
        if self.finish:
            game.on("triggerEnter", self.reached, self.finish)

    def collect(self, points):
        self.score += points
        self.show()
        if self.score >= self.goal and self.door:
            self.door.get_script("Door").open()

    def reached(self, event):
        if event.other and event.other.player and not self.won:
            self.won = True
            self.display.ui.text = f"You made it in {game.time:.0f} seconds!"

    def show(self):
        if self.display:
            self.display.ui.text = f"Gems: {self.score} / {self.goal}"
