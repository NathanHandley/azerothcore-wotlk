-- Astral veil controls. Preserve localized parent text and extend only the original syntax.
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwastral veil', 2, 'Syntax: .mwastral veil <world> [auto|clear|emberveil|terraveil|lightveil|growveil|aquaveil|gloamveil]. A forced veil lasts until auto or server restart.')
ON DUPLICATE KEY UPDATE `help` = VALUES(`help`);
UPDATE `command` SET `help` = REPLACE(`help`, 'spawn|go|open|access', 'spawn|go|open|access|veil')
WHERE `name` = 'mwastral' AND `help` NOT LIKE '%access|veil%';
